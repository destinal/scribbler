/*
 * gd32dump: read the whole flash of a GD32 behind Creality's serial boot loader, loader
 * included, and leave the chip exactly as it was.
 *
 *  1. Reset the chip and handshake with its loader (0x75).
 *  2. Read the loader ID and app version (00 ff) and the page size (03 fc).
 *  3. Upload a 56-byte dumper to the app's start (0x08003000). The loader rewrites a
 *     page by reading, merging and writing it back, so only those 56 bytes change: the
 *     app's SP, reset vector and 12 fault/system vectors. No app code is touched.
 *  4. Start it. It streams the whole flash on the loader's USART, over and over.
 *     Capture until two consecutive copies agree.
 *  5. Rebuild the 56 bytes from the rest of the dump. In every Creality Klipper build the
 *     reset handler is "cpsid i; r3 = SP; r2 = start; mov sp, r3; bx r2" (giving both
 *     the SP and the reset address), and vectors 0x08-0x37 hold the default handler,
 *     which the rest of the table repeats. If Creality's firmware file for this exact
 *     version is found, the rebuild is checked against it.
 *  6. Reset again and upload those 56 original bytes: the flash is as before.
 *  7. Check the version, optionally read the flash back over SWD (K1 mcu0 only), and
 *     start the app.
 *
 * Runs on the K1 itself: under nocry recovery (reset via the GPIO character device, then
 * the lines stay held by a small background process, as Creality's mcu_reset.sh leaves
 * them) or on the stock system (reset via /usr/bin/mcu_reset.sh; stop Klipper first).
 *
 * usage: gd32dump [options]
 *   --tty DEV          serial port (default /dev/ttyS7, the K1's mcu0)
 *   --out DIR          where to write the images (default .)
 *   --fw-dir DIR       Creality's firmware folder (default /usr/share/klipper/fw)
 *   --usart ADDR       the loader's USART base (default 0x40004400, USART1)
 *   --usart-style S    f1 (GD32F30x: STAT +0x00, DATA +0x04, default) or
 *                      e23 (GD32E23x: STAT +0x1C, TDATA +0x28)
 *   --flash-kib N      flash size in KiB, given to the dumper instead of it reading the
 *                      chip's size register at 0x1FFFF7E0 (for chips that keep it elsewhere)
 *   --reset M          auto (default), gpio, script or none
 *   --swd-verify       after restoring, read the flash over SWD and compare (K1 mcu0)
 *   --force            allow loader IDs this tool has not been tested with
 *   --dump-only        stop after step 5: leave the dumper in the chip (not recommended)
 *   --restore FILE     instead of dumping, write the app's first 56 bytes back from FILE:
 *                      for a chip left holding the dumper, its bytes rebuilt by other means.
 *                      FILE is a whole-flash image (from 0x08000000, as this tool saves
 *                      them) or an app image (from 0x08003000, as Creality's files are); it
 *                      must carry the chip's own app version, and its 56 bytes must look
 *                      like a vector table (an SP in RAM, Thumb addresses inside the app)
 *   --no-busy-check    skip the check that no other process has the port open (tests)
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <dirent.h>
#include <termios.h>
#include <time.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <linux/gpio.h>

#define APP_BASE   0x08003000u
#define APP_OFF    0x3000u
#define STREAM_LEN 56

/* stream.S, assembled at 0x08003000 (Thumb-1). Patched: word at 0x30 = USART base;
 * halfwords at 0x24 (ldr r3,[r0,#STAT]) and 0x2A (str r2,[r0,#DATA]). With --flash-kib,
 * the ldrh at 0x0E becomes a nop and the word at 0x34 holds the size in KiB itself. */
static const uint8_t stream_bin[STREAM_LEN] = {
  0x00,0x04,0x00,0x20, 0x09,0x30,0x00,0x08, 0x72,0xb6,0x09,0x48,
  0x09,0x4c,0x24,0x88, 0xa4,0x02,0x08,0x25, 0x2d,0x06,0x64,0x19,
  0x29,0x00,0x0a,0x78, 0x49,0x1c,0xa1,0x42, 0x00,0xd1,0x29,0x00,
  0x03,0x68,0x1b,0x06, 0xfc,0xd5,0x42,0x60, 0xf5,0xe7,0xc0,0x46,
  0x00,0x44,0x00,0x40, 0xe0,0xf7,0xff,0x1f
};

static const char *tty = "/dev/ttyS7", *outdir = ".", *fwdir = "/usr/share/klipper/fw";
static const char *reset_mode = "auto";
static uint32_t usart = 0x40004400u, flash_kib = 0;
static int e23 = 0, swd_verify = 0, force = 0, dump_only = 0, busy_check = 1;
static int fd = -1;
static const char *restore_file = 0;

static double now(void){ struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return t.tv_sec + t.tv_nsec/1e9; }
static void msleep(int ms){ struct timespec t = { ms/1000, (ms%1000)*1000000L }; nanosleep(&t,0); }
static void die(int code, const char *fmt, ...) __attribute__((format(printf,2,3)));
#include <stdarg.h>
static void die(int code, const char *fmt, ...){
  va_list a; va_start(a,fmt); fprintf(stderr,"gd32dump: "); vfprintf(stderr,fmt,a); fprintf(stderr,"\n"); va_end(a); exit(code);
}

/* ---------- serial ---------- */
static void open_tty(void){
  fd = open(tty, O_RDWR|O_NOCTTY|O_NONBLOCK);
  if(fd < 0) die(1,"%s: %s", tty, strerror(errno));
  struct termios t; tcgetattr(fd,&t); cfmakeraw(&t);
  cfsetispeed(&t,B115200); cfsetospeed(&t,B115200);
  t.c_cflag |= CLOCAL|CREAD; t.c_cflag &= ~CRTSCTS; t.c_cc[VMIN]=0; t.c_cc[VTIME]=0;
  tcsetattr(fd,TCSANOW,&t); tcflush(fd,TCIOFLUSH);
}
static void wr(const void *p, int n){
  const uint8_t *b = p;
  while(n > 0){ int k = write(fd,b,n); if(k > 0){ b += k; n -= k; } else if(errno != EAGAIN) die(1,"write: %s",strerror(errno)); else msleep(1); }
  tcdrain(fd);
}
/* read exactly n bytes, or fewer if timeout_ms passes with nothing new */
static int rd(uint8_t *b, int n, int timeout_ms){
  int got = 0; double last = now();
  while(got < n){
    fd_set r; FD_ZERO(&r); FD_SET(fd,&r); struct timeval tv = {0,20000};
    if(select(fd+1,&r,0,0,&tv) > 0){ int k = read(fd,b+got,n-got); if(k > 0){ got += k; last = now(); } }
    if((now()-last)*1000 > timeout_ms) break;
  }
  return got;
}
static uint8_t check(const uint8_t *p, int n){ unsigned s = 0; while(n--) s += *p++; return (uint8_t)~s; }
static void cmd(uint8_t c){ uint8_t f[2] = { c, (uint8_t)~c }; wr(f,2); }
static int answer(int timeout_ms){ uint8_t a[2]; if(rd(a,2,timeout_ms) < 2) return -1; return a[0] << 8 | a[1]; }

/* make sure nobody else (Klipper) has the port open */
static void tty_free_or_die(void){
  char want[256]; if(!realpath(tty,want)) snprintf(want,sizeof want,"%s",tty);
  DIR *d = opendir("/proc"); struct dirent *e; if(!d) return;
  while((e = readdir(d))){
    if(e->d_name[0] < '1' || e->d_name[0] > '9' || atoi(e->d_name) == getpid()) continue;
    char p[300]; snprintf(p,sizeof p,"/proc/%s/fd",e->d_name);
    DIR *f = opendir(p); struct dirent *g; if(!f) continue;
    while((g = readdir(f))){
      char l[600], t[256]; snprintf(l,sizeof l,"%s/%s",p,g->d_name);
      ssize_t k = readlink(l,t,sizeof t-1); if(k <= 0) continue; t[k] = 0;
      if(!strcmp(t,want)){
        char c[64] = "?"; snprintf(p,sizeof p,"/proc/%s/comm",e->d_name);
        FILE *cf = fopen(p,"r"); if(cf){ if(fgets(c,sizeof c,cf)) c[strcspn(c,"\n")] = 0; fclose(cf); }
        die(1,"%s is in use by process %s (%s). Stop it first (on the stock system: /etc/init.d/S55klipper_service stop).", tty, e->d_name, c);
      }
    }
    closedir(f);
  }
  closedir(d);
}

/* ---------- reset (K1: power PB28 = gpiochip1:28, reset PA07 = gpiochip0:7) ---------- */
static int pwr_fd = -1, rst_fd = -1;
#define HOLD_PIDFILE "/tmp/gd32dump-hold.pid"
static int line_req(const char *chip, unsigned line, int val){
  int c = open(chip,O_RDONLY); if(c < 0) return -1;
  struct gpio_v2_line_request r; memset(&r,0,sizeof r);
  r.offsets[0] = line; r.num_lines = 1; strcpy(r.consumer,"gd32dump");
  r.config.flags = GPIO_V2_LINE_FLAG_OUTPUT; r.config.num_attrs = 1;
  r.config.attrs[0].attr.id = GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
  r.config.attrs[0].attr.values = val ? 1 : 0; r.config.attrs[0].mask = 1;
  int k = ioctl(c,GPIO_V2_GET_LINE_IOCTL,&r); int er = errno; close(c);
  if(k < 0){ errno = er; return -1; }
  return r.fd;
}
static void line_set(int lfd, int v){ struct gpio_v2_line_values x = { v ? 1 : 0, 1 }; ioctl(lfd,GPIO_V2_LINE_SET_VALUES_IOCTL,&x); }
/* stop an earlier holder of the lines: ours (pidfile) or the bring-up helper gpioctl */
static void release_holders(void){
  FILE *f = fopen(HOLD_PIDFILE,"r"); int pid;
  if(f){ if(fscanf(f,"%d",&pid) == 1 && pid > 1) kill(pid,SIGKILL); fclose(f); unlink(HOLD_PIDFILE); }
  DIR *d = opendir("/proc"); struct dirent *e;
  while(d && (e = readdir(d))){
    char p[300], c[64] = ""; snprintf(p,sizeof p,"/proc/%s/comm",e->d_name);
    FILE *cf = fopen(p,"r"); if(!cf) continue;
    if(fgets(c,sizeof c,cf) && !strcmp(c,"gpioctl\n")) kill(atoi(e->d_name),SIGKILL);
    fclose(cf);
  }
  if(d) closedir(d);
  msleep(200);
}
static int gpio_mode;   /* 1 = we hold the lines */
static void reset_chip(void){
  if(!strcmp(reset_mode,"none")){ fprintf(stderr,"  (no reset: power-cycle the chip now)\n"); return; }
  int try_gpio = !strcmp(reset_mode,"gpio") || !strcmp(reset_mode,"auto");
  if(try_gpio && pwr_fd < 0){
    release_holders();
    pwr_fd = line_req("/dev/gpiochip1",28,0);
    rst_fd = pwr_fd >= 0 ? line_req("/dev/gpiochip0",7,0) : -1;
    if(pwr_fd >= 0 && rst_fd >= 0) gpio_mode = 1;
    else {
      if(pwr_fd >= 0){ close(pwr_fd); pwr_fd = -1; }
      if(!strcmp(reset_mode,"gpio")) die(1,"cannot claim the K1's power and reset lines: %s", strerror(errno));
    }
  }
  if(gpio_mode){
    line_set(pwr_fd,0); line_set(rst_fd,0); msleep(1000);
    line_set(pwr_fd,1); line_set(rst_fd,1);
    return;
  }
  if(access("/usr/bin/mcu_reset.sh",X_OK) == 0){
    if(system("/usr/bin/mcu_reset.sh >/dev/null 2>&1") != 0) die(1,"mcu_reset.sh failed");
    return;
  }
  die(1,"no way to reset the chip (no GPIO character device, no /usr/bin/mcu_reset.sh); try --reset none");
}
static void keep_lines_held(void){
  if(!gpio_mode) return;
  pid_t p = fork();
  if(p == 0){
    setsid(); close(fd); close(0); close(1); close(2);
    FILE *f = fopen(HOLD_PIDFILE,"w"); if(f){ fprintf(f,"%d\n",getpid()); fclose(f); }
    for(;;) pause();
  }
}

/* ---------- loader ---------- */
static uint8_t version[25];
static void handshake(void){
  /* success = exactly one byte, 0x75, in a quiet 150 ms window: a byte left over from a
   * stream (which can be 0x75 too) arrives with others and doesn't count */
  double t0 = now();
  while(now()-t0 < 20){
    tcflush(fd,TCIFLUSH);
    uint8_t h = 0x75, a[64]; wr(&h,1);
    int n = 0; double w0 = now();
    while(now()-w0 < 0.15 && n < 64){
      fd_set r; FD_ZERO(&r); FD_SET(fd,&r); struct timeval tv = {0,10000};
      if(select(fd+1,&r,0,0,&tv) > 0){ int k = read(fd,a+n,64-n); if(k > 0) n += k; }
    }
    if(n == 1 && a[0] == 0x75){ tcflush(fd,TCIFLUSH); return; }
  }
  die(2,"no answer to the 0x75 handshake within 20 s (wrong port, or the loader already started the app)");
}
static void read_version(uint8_t v[25]){
  uint8_t b[26]; cmd(0x00);
  if(rd(b,26,1500) != 26 || check(b,25) != b[25]) die(2,"no valid answer to the version command (00 ff)");
  memcpy(v,b,25);
}
static int page_size(void){
  uint8_t b[2]; cmd(0x03);
  if(rd(b,2,1500) != 2 || check(b,1) != b[1]) return -1;
  return b[0];
}
static void upload(const uint8_t *data, uint32_t len){
  cmd(0x01); int a = answer(1500);
  if(a != 0x758a) die(3,"upload command refused (%04x)",a);
  uint8_t l[5] = { len, len>>8, len>>16, len>>24, 0 }; l[4] = check(l,4);
  wr(l,5); a = answer(1500);
  if(a != 0x758a) die(3,"upload length refused (%04x)",a);
  uint8_t *f = malloc(len+1); memcpy(f,data,len); f[len] = check(data,len);
  wr(f,len+1); free(f);
  a = answer(3000);   /* the loader ends a short chunk after ~1 s of silence */
  if(a != 0x20df) die(3,"upload not accepted (%04x)%s",a, a == 0x21de ? ": flash write failed" : "");
}
static void start_app(void){
  cmd(0x02); int a = answer(1500);
  if(a != 0x758a) die(3,"start refused (%04x): the app is not valid",a);
}

/* ---------- capture ---------- */
static const uint32_t sizes_kib[] = { 16,32,64,128,256,384,512,768,1024,1536,2048,3072 };
static uint8_t *capture(uint32_t *size_out){
  size_t cap = 4u*3072*1024, n = 0; uint8_t *b = malloc(cap); if(!b) die(1,"out of memory");
  uint32_t S = 0; double last = now(), t0 = now(), shown = 0;
  for(;;){
    fd_set r; FD_ZERO(&r); FD_SET(fd,&r); struct timeval tv = {0,100000};
    if(select(fd+1,&r,0,0,&tv) > 0){ ssize_t k = read(fd,b+n,cap-n); if(k > 0){ n += k; last = now(); } }
    if(now()-last > 3){
      if(!n) die(4,"the dumper sent nothing: check --usart and --usart-style. It stays in the chip; run again with the right ones");
      die(4,"the dumper stopped after %zu bytes%s. It stays in the chip; run again%s", n, S ? "" : " without the stream repeating",
          S || flash_kib ? "" : " with --flash-kib (it probably read a wrong flash size)");
    }
    if(now()-shown >= 1){ shown = now(); fprintf(stderr,"\r  %zu KiB received (%.0f s)", n/1024, now()-t0); }
    if(!S && flash_kib && n >= flash_kib*1024u+4096 && !memcmp(b,b+flash_kib*1024u,4096)){
      S = flash_kib*1024u; fprintf(stderr,"\r  flash size %u KiB; reading a second copy to check\n", flash_kib);
    }
    if(!S && flash_kib && n >= flash_kib*1024u+4096) die(4,"the stream does not repeat every %u KiB: is --flash-kib right?", flash_kib);
    if(!S && !flash_kib) for(unsigned i = 0; i < sizeof sizes_kib/sizeof *sizes_kib; i++){
      uint32_t s = sizes_kib[i]*1024; if(n < s+4096) break;
      if(!memcmp(b,b+s,4096)){ S = s; fprintf(stderr,"\r  flash size %u KiB; reading a second copy to check\n", s/1024); break; }
    }
    if(S){
      int c = (int)(n / S);
      for(int i = 0; i+1 < c; i++)            /* any two consecutive whole copies that agree */
        if(!memcmp(b+(size_t)i*S, b+(size_t)(i+1)*S, S)){
          fprintf(stderr,"\r  copies %d and %d agree (%u bytes each)            \n", i+1, i+2, S);
          memmove(b, b+(size_t)i*S, S); *size_out = S; return b;
        }
      if(c >= 4) die(4,"four copies and no two consecutive ones agree: the serial link is unreliable");
    }
    if(n >= cap) die(4,"no repeat found in %zu bytes", n);
  }
}

/* ---------- rebuild ---------- */
static int movw_imm(uint16_t a, uint16_t b){ return ((a&0xf)<<12)|(((a>>10)&1)<<11)|(((b>>12)&7)<<8)|(b&0xff); }
/* fills out[STREAM_LEN] with the app's original first bytes; 0 on success */
static int rebuild(const uint8_t *img, uint32_t S, uint8_t *out, char *why, size_t whylen){
  const uint8_t *app = img + APP_OFF; uint32_t alen = S - APP_OFF;
  /* default handler: most common non-zero vector from 0x38 to 0x200 */
  uint32_t best = 0; int bestn = 0;
  for(uint32_t i = 0x38; i < 0x200; i += 4){
    uint32_t v; memcpy(&v,app+i,4); if(!v) continue; int c = 0;
    for(uint32_t j = 0x38; j < 0x200; j += 4){ uint32_t w; memcpy(&w,app+j,4); c += (w == v); }
    if(c > bestn){ bestn = c; best = v; }
  }
  if(bestn < 4){ snprintf(why,whylen,"no repeated default handler in the vector table"); return -1; }
  int hits = 0; uint32_t sp = 0, reset = 0;
  for(uint32_t i = 0x200; i+28 <= alen; i += 2){
    if(app[i] != 0x72 || app[i+1] != 0xb6) continue;
    int k = -1;
    for(int j = 2; j <= 24; j += 2) if(!memcmp(app+i+j,"\x9d\x46\x10\x47",4)){ k = j; break; }
    if(k < 0) continue;
    uint32_t s = 0; int ok = 0;
    if(app[i+2] == 0x02 && app[i+3] == 0x4b){ uint32_t lit = (i+2+4+8) & ~3u; if(lit+4 <= alen){ memcpy(&s,app+lit,4); ok = 1; } }
    else {
      int lo = -1, hi = -1;
      for(int j = 2; j+4 <= k; j += 2){
        uint16_t a = app[i+j] | app[i+j+1]<<8, b = app[i+j+2] | app[i+j+3]<<8;
        if((a & 0xfbf0) == 0xf240 && ((b>>8)&0xf) == 3) lo = movw_imm(a,b);
        if((a & 0xfbf0) == 0xf2c0 && ((b>>8)&0xf) == 3) hi = movw_imm(a,b);
      }
      if(lo >= 0 && hi >= 0){ s = (uint32_t)hi<<16 | lo; ok = 1; }
    }
    if(ok){ hits++; sp = s; reset = APP_BASE + i + 1; }
  }
  if(hits != 1){ snprintf(why,whylen,"found %d Klipper reset handlers, expected exactly 1", hits); return -1; }
  if((sp & 0xff000000u) != 0x20000000u && (sp & 0xff000000u) != 0x24000000u){ snprintf(why,whylen,"implausible initial SP %08x",sp); return -1; }
  memcpy(out,&sp,4); memcpy(out+4,&reset,4);
  for(int i = 8; i < STREAM_LEN; i += 4) memcpy(out+i,&best,4);
  return 0;
}
/* Creality's file for this exact loader ID and version, if present */
static uint8_t *find_fw(const char *name, uint32_t *len, char *path, size_t plen){
  char p[512]; DIR *d = opendir(fwdir); struct dirent *e;
  snprintf(p,sizeof p,"%s/%s",fwdir,name);
  for(;;){
    FILE *f = fopen(p,"rb");
    if(f){
      fseek(f,0,SEEK_END); long l = ftell(f); fseek(f,0,SEEK_SET);
      uint8_t *b = malloc(l); if(fread(b,1,l,f) != (size_t)l){ free(b); b = 0; }
      fclose(f); if(d) closedir(d);
      if(b){ *len = l; snprintf(path,plen,"%s",p); }
      return b;
    }
    if(!d) return 0;
    do { e = readdir(d); } while(e && e->d_name[0] == '.');
    if(!e){ closedir(d); return 0; }
    snprintf(p,sizeof p,"%s/%s/%s",fwdir,e->d_name,name);
  }
}
static void save(const char *name, const uint8_t *b, uint32_t n){
  char p[512]; snprintf(p,sizeof p,"%s/%s",outdir,name);
  FILE *f = fopen(p,"wb"); if(!f || fwrite(b,1,n,f) != n) die(1,"%s: %s",p,strerror(errno));
  fclose(f); fprintf(stderr,"  wrote %s\n",p);
}

/* ---------- SWD read-back (K1 mcu0: SWCLK = GPA06, SWDIO = GPA10) ---------- */
static volatile uint32_t *gpa; static int swd_dfd, swd_cfd;
#define SWCLK (1u<<6)
#define SWDIO (1u<<10)
static void sdly(void){ (void)gpa[0]; (void)gpa[0]; }
static void swd_cfg(int out){
  struct gpio_v2_line_config c; memset(&c,0,sizeof c);
  c.flags = out ? GPIO_V2_LINE_FLAG_OUTPUT : GPIO_V2_LINE_FLAG_INPUT;
  if(out){ c.num_attrs = 1; c.attrs[0].attr.id = GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES; c.attrs[0].attr.values = 1; c.attrs[0].mask = 1; }
  ioctl(swd_dfd,GPIO_V2_LINE_SET_CONFIG_IOCTL,&c);
}
static void wb(int b){ gpa[b ? 0x44/4 : 0x48/4] = SWDIO; sdly(); gpa[0x44/4] = SWCLK; sdly(); gpa[0x48/4] = SWCLK; }
static int rb(void){ sdly(); int b = (gpa[0] & SWDIO) != 0; gpa[0x44/4] = SWCLK; sdly(); gpa[0x48/4] = SWCLK; return b; }
static void wbs(uint32_t v, int n){ while(n--){ wb(v&1); v >>= 1; } }
static uint32_t rbs(int n){ uint32_t v = 0; for(int i = 0; i < n; i++) v |= (uint32_t)rb() << i; return v; }
static int sx1(int ap, int rnw, int a, uint32_t *d){
  int a2 = (a>>2)&1, a3 = (a>>3)&1, par = (ap+rnw+a2+a3)&1;
  wbs(1 | ap<<1 | rnw<<2 | a2<<3 | a3<<4 | par<<5 | 1u<<7, 8);
  swd_cfg(0); rb(); int ack = rbs(3);
  if(ack == 1){
    if(rnw){ uint32_t v = rbs(32); int p = rb(); rb(); swd_cfg(1); if((__builtin_popcount(v)&1) != p){ wbs(0,8); return 8; } *d = v; }
    else { rb(); swd_cfg(1); wbs(*d,32); wb(__builtin_popcount(*d)&1); }
  } else { rb(); swd_cfg(1); }
  wbs(0,8); return ack;
}
static int sx(int ap, int rnw, int a, uint32_t *d){ int k = 0; for(int t = 0; t < 200; t++){ k = sx1(ap,rnw,a,d); if(k != 2) break; } return k; }
static int swd_read_flash(uint8_t *out, uint32_t S){
  int m = open("/dev/mem",O_RDWR|O_SYNC); if(m < 0) return -1;
  gpa = mmap(0,0x1000,PROT_READ|PROT_WRITE,MAP_SHARED,m,0x10010000); if(gpa == MAP_FAILED) return -1;
  int c = open("/dev/gpiochip0",O_RDONLY); if(c < 0) return -1;
  struct gpio_v2_line_request r; memset(&r,0,sizeof r);
  r.offsets[0] = 6; r.num_lines = 1; strcpy(r.consumer,"gd32dump-swd"); r.config.flags = GPIO_V2_LINE_FLAG_OUTPUT;
  if(ioctl(c,GPIO_V2_GET_LINE_IOCTL,&r) < 0) return -1;
  swd_cfd = r.fd;
  r.offsets[0] = 10; r.config.num_attrs = 1; r.config.attrs[0].attr.id = GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
  r.config.attrs[0].attr.values = 1; r.config.attrs[0].mask = 1;
  if(ioctl(c,GPIO_V2_GET_LINE_IOCTL,&r) < 0) return -1;
  swd_dfd = r.fd; close(c);
  wbs(~0u,32); wbs(~0u,28); wbs(0xE79E,16); wbs(~0u,32); wbs(~0u,28); wbs(0,8);
  uint32_t v, x; int rc = -1;
  if(sx(0,1,0,&v) != 1) goto out;
  x = 0x1E; sx(0,0,0,&x); x = 0x50000000; sx(0,0,4,&x);
  for(int i = 0; i < 100; i++){ if(sx(0,1,4,&v) == 1 && (v & 0xA0000000u) == 0xA0000000u) break; }
  x = 0; sx(0,0,8,&x); x = 0x23000012; if(sx(1,0,0,&x) != 1) goto out;
  for(uint32_t off = 0; off < S; off += 1024){
    uint32_t w[256], dummy; x = 0x08000000u + off;
    if(sx(1,0,4,&x) != 1 || sx(1,1,0xC,&dummy) != 1) goto out;
    for(int i = 0; i < 256; i++) if((i < 255 ? sx(1,1,0xC,&w[i]) : sx(0,1,0xC,&w[i])) != 1) goto out;
    memcpy(out+off,w,1024);
  }
  rc = 0;
out:
  swd_cfg(0); { struct gpio_v2_line_config cc; memset(&cc,0,sizeof cc); cc.flags = GPIO_V2_LINE_FLAG_INPUT; ioctl(swd_cfd,GPIO_V2_LINE_SET_CONFIG_IOCTL,&cc); }
  close(swd_dfd); close(swd_cfd); munmap((void*)gpa,0x1000); close(m);
  return rc;
}

/* ---------- --restore ---------- */
/* Write the app's first 56 bytes back from a file: for a chip left holding the dumper
 * after the rebuild failed and the bytes were rebuilt some other way. The file is checked
 * before the chip is touched; only its version is checked against the chip's after. */
static uint8_t *rfile; static long rlen; static uint32_t rbase;
static int app_version_at(const uint8_t *v){
  for(int i = 0; i < 12; i++) if(v[i] < 0x20 || v[i] > 0x7e) return 0;
  return v[4] == '_' && v[8] == '_';
}
static void restore_load(const char *file){
  FILE *f = fopen(file,"rb"); if(!f) die(1,"%s: %s",file,strerror(errno));
  fseek(f,0,SEEK_END); rlen = ftell(f); fseek(f,0,SEEK_SET);
  rfile = malloc(rlen > 0 ? rlen : 1);
  if(rlen <= 0 || fread(rfile,1,rlen,f) != (size_t)rlen) die(1,"%s: cannot read it",file);
  fclose(f);
  /* the app's start in the file: 0x200 before its version string */
  if(rlen >= APP_OFF+0x20C && app_version_at(rfile+APP_OFF+0x200)) rbase = APP_OFF;
  else if(rlen >= 0x20C && app_version_at(rfile+0x200)) rbase = 0;
  else die(5,"%s: no app version string at 0x3200 (a whole-flash image) or 0x200 (an app image)",file);
  const uint8_t *o = rfile + rbase;
  if(!memcmp(o+8,stream_bin+8,4)) die(5,"%s holds the dumper, not the original bytes (an -as-read image?): give a -flash image or your own rebuild",file);
  uint32_t w[STREAM_LEN/4], end = APP_BASE + (uint32_t)(rlen - rbase);
  memcpy(w,o,STREAM_LEN);
  char bad[160] = "";
  if((w[0] & 3) || w[0] < 0x20000000u || w[0] > 0x20100000u) snprintf(bad,sizeof bad,"the SP %08x is not a word-aligned RAM address",w[0]);
  for(int i = 1; i < STREAM_LEN/4 && !bad[0]; i++){
    if(i > 1 && w[i] == 0) continue;   /* reserved slots may be zero */
    if(!(w[i] & 1) || w[i] < APP_BASE || w[i] >= end)
      snprintf(bad,sizeof bad,"vector %d (+0x%02x) = %08x is not a Thumb address inside the app",i,i*4,w[i]);
  }
  fprintf(stderr,"Restoring from %s (app %.12s, at its offset 0x%x)\n",file,(const char *)o+0x200,rbase);
  fprintf(stderr,"  SP %08x, reset %08x, NMI %08x, HardFault %08x\n",w[0],w[1],w[2],w[3]);
  if(bad[0]) die(5,"%s: not a vector table this chip could start from; nothing written",bad);
}
static int restore(const char *id, const char *ver){
  if(memcmp(rfile+rbase+0x200,ver,12)) die(5,"the file's app is %.12s, the chip's is %s: not this chip's image; nothing written",(const char *)rfile+rbase+0x200,ver);
  fprintf(stderr,"3. Writing back the %d bytes\n",STREAM_LEN);
  upload(rfile+rbase,STREAM_LEN);
  uint8_t v2[25]; read_version(v2);
  if(memcmp(v2,version,25)) die(6,"the version after restoring differs from before");
  fprintf(stderr,"4. Version matches (%s-%s)\n",id,ver);
  if(swd_verify){
    if(rbase != APP_OFF) fprintf(stderr,"  --swd-verify needs a whole-flash image; not verified\n");
    else {
      uint8_t *back = malloc(rlen);
      if(swd_read_flash(back,rlen)) fprintf(stderr,"  SWD read-back failed; not verified\n");
      else if(memcmp(back,rfile,rlen)) die(7,"SWD read-back differs from the file");
      else fprintf(stderr,"  SWD read-back: the whole flash equals the file\n");
      free(back);
    }
  }
  start_app();
  fprintf(stderr,"Done: the app is running again.\n");
  keep_lines_held();
  return 0;
}

/* ---------- main ---------- */
int main(int argc, char **argv){
  for(int i = 1; i < argc; i++){
    const char *a = argv[i]; const char *v = i+1 < argc ? argv[i+1] : 0;
    if(!strcmp(a,"--tty") && v){ tty = v; i++; }
    else if(!strcmp(a,"--out") && v){ outdir = v; i++; }
    else if(!strcmp(a,"--fw-dir") && v){ fwdir = v; i++; }
    else if(!strcmp(a,"--usart") && v){ usart = strtoul(v,0,0); i++; }
    else if(!strcmp(a,"--usart-style") && v){ if(!strcmp(v,"e23")) e23 = 1; else if(strcmp(v,"f1")) die(1,"--usart-style: f1 or e23"); i++; }
    else if(!strcmp(a,"--reset") && v){ reset_mode = v; i++; }
    else if(!strcmp(a,"--flash-kib") && v){ flash_kib = strtoul(v,0,0); if(flash_kib < 16 || flash_kib > 4096) die(1,"--flash-kib: 16 to 4096"); i++; }
    else if(!strcmp(a,"--swd-verify")) swd_verify = 1;
    else if(!strcmp(a,"--force")) force = 1;
    else if(!strcmp(a,"--dump-only")) dump_only = 1;
    else if(!strcmp(a,"--restore") && v){ restore_file = v; i++; }
    else if(!strcmp(a,"--no-busy-check")) busy_check = 0;
    else { fprintf(stderr,"usage: %s [--tty DEV] [--out DIR] [--fw-dir DIR] [--usart ADDR] [--usart-style f1|e23]\n"
                          "        [--flash-kib N] [--reset auto|gpio|script|none] [--swd-verify] [--force] [--dump-only]\n"
                          "        [--restore FILE] [--no-busy-check]\n", argv[0]); return 1; }
  }
  setvbuf(stdout,0,_IONBF,0);
  if(restore_file) restore_load(restore_file);
  if(busy_check) tty_free_or_die();
  open_tty();

  fprintf(stderr,"1. Resetting the chip and handshaking with its loader\n");
  reset_chip(); handshake();
  read_version(version);
  char id[13], ver[13], name[64];
  memcpy(id,version,12); id[12] = 0; memcpy(ver,version+13,12); ver[12] = 0;
  for(int i = 0; i < 12; i++) if(ver[i] < 0x20 || ver[i] > 0x7e) ver[i] = '?';
  int ps = page_size();
  fprintf(stderr,"2. Loader %s, app %s, page size %d KiB\n", id, ver, ps);
  if(ver[4] != '_' || ver[8] != '_') die(2,"the app is not valid ('_' missing at +0x204/+0x208): there is no app to keep, and this dumper relies on its version string");
  if(strncmp(id+9,"G32",3) && !force) die(2,"loader %s has not been tested with this tool (only *_G32); --force to try, with the right --usart/--usart-style", id);
  if(restore_file) return restore(id,ver);

  uint8_t dumper[STREAM_LEN]; memcpy(dumper,stream_bin,STREAM_LEN);
  memcpy(dumper+0x30,&usart,4);
  if(e23){ uint16_t l = 0x6800 | (0x1C/4)<<6 | 0<<3 | 3, s = 0x6000 | (0x28/4)<<6 | 0<<3 | 2; memcpy(dumper+0x24,&l,2); memcpy(dumper+0x2A,&s,2); }
  if(flash_kib){ dumper[0x0E] = 0xc0; dumper[0x0F] = 0x46; memcpy(dumper+0x34,&flash_kib,4); }
  fprintf(stderr,"3. Uploading the %d-byte dumper (USART %08x, %s registers, flash size %s)\n", STREAM_LEN, usart,
          e23 ? "E23x" : "F30x", flash_kib ? "given" : "from the chip");
  upload(dumper,STREAM_LEN);
  fprintf(stderr,"4. Starting it and reading the flash (about 46 s per copy for 512 KiB)\n");
  start_app();
  uint32_t S; uint8_t *img = capture(&S);
  if(memcmp(img+APP_OFF,dumper,STREAM_LEN)) die(4,"the dump does not hold the dumper at 0x08003000: misaligned stream");
  snprintf(name,sizeof name,"%s-%s-as-read.bin",id,ver); save(name,img,S);

  fprintf(stderr,"5. Rebuilding the %d bytes the dumper replaced\n", STREAM_LEN);
  uint8_t orig[STREAM_LEN]; char why[128] = "";
  int rb_ok = rebuild(img,S,orig,why,sizeof why) == 0;
  char fwname[64], fwpath[600] = ""; uint32_t fwlen = 0;
  snprintf(fwname,sizeof fwname,"%s-%s.bin",id,ver);
  uint8_t *fw = find_fw(fwname,&fwlen,fwpath,sizeof fwpath);
  int fw_rest_ok = fw && fwlen > STREAM_LEN && APP_OFF+fwlen <= S && !memcmp(fw+STREAM_LEN,img+APP_OFF+STREAM_LEN,fwlen-STREAM_LEN);
  if(rb_ok){
    uint32_t sp, rs; memcpy(&sp,orig,4); memcpy(&rs,orig+4,4);
    fprintf(stderr,"  SP %08x, reset %08x, default handler %02x%02x%02x%02x\n", sp, rs, orig[11],orig[10],orig[9],orig[8]);
    if(fw_rest_ok) fprintf(stderr,"  Creality's %s %s the rebuild\n", fwpath, memcmp(fw,orig,STREAM_LEN) ? "DISAGREES with" : "agrees with");
    if(fw_rest_ok && memcmp(fw,orig,STREAM_LEN)) die(5,"rebuild and firmware file disagree; the dumper stays in the chip. Nothing restored.");
  } else if(fw_rest_ok){
    fprintf(stderr,"  rebuild failed (%s); using %s, whose other bytes match the dump\n", why, fwpath);
    memcpy(orig,fw,STREAM_LEN); rb_ok = 1;
  } else {
    die(5,"cannot rebuild the original bytes (%s) and no matching %s was found. The dumper stays in the chip; the dump is in %s.", why, fwname, outdir);
  }
  memcpy(img+APP_OFF,orig,STREAM_LEN);
  snprintf(name,sizeof name,"%s-%s-flash.bin",id,ver); save(name,img,S);
  if(dump_only){ fprintf(stderr,"--dump-only: the dumper stays in the chip.\n"); keep_lines_held(); return 0; }

  fprintf(stderr,"6. Resetting and writing the original %d bytes back\n", STREAM_LEN);
  reset_chip(); handshake();
  upload(orig,STREAM_LEN);
  uint8_t v2[25]; read_version(v2);
  if(memcmp(v2,version,25)) die(6,"the version after restoring differs from before");
  fprintf(stderr,"7. Version matches (%s-%s)\n", id, ver);
  if(swd_verify){
    uint8_t *back = malloc(S);
    if(swd_read_flash(back,S)) fprintf(stderr,"  SWD read-back failed; not verified\n");
    else if(memcmp(back,img,S)) die(7,"SWD read-back differs from the rebuilt image");
    else fprintf(stderr,"  SWD read-back: the whole flash equals the rebuilt image\n");
    free(back);
  }
  start_app();
  fprintf(stderr,"Done: the app is running again.\n");
  keep_lines_held();
  return 0;
}
