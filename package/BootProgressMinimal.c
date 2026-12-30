// SPDX-License-Identifier: BSD-2-Clause-Patent
// Safe bounded boot_progress_* hooks & process/display diagnostics for DBY-W09 macOS 27.3 (T version).
// Direct links to DbyWsCrashProbe.c (same libBootProgress.a), retries on partial/non-64 capture,
// forwards EL0 traps to dby_ws_record_trap, and adds AppleDisplay status (ad=<att>/<kext>).

#ifdef DBY_BOOT_DIAG_HOST_TEST
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#else
#include <stdint.h>
#include <stddef.h>
extern int printf(const char *fmt, ...);
extern int snprintf(char *str, size_t size, const char *fmt, ...);
#endif

char boot_progress_panic_text[1024];
char boot_progress_ext[8][48];

extern int dby_ws_capture_crash(int pid, int sig, char *bt_out, size_t bt_cap, char *msg_out, size_t msg_cap);
extern void dby_ws_record_trap(void *saved, unsigned esr, uint64_t far);

#ifndef DBY_BOOT_DIAG_HOST_TEST
extern volatile uint32_t native_legacy_stage __attribute__((weak_import));
extern volatile int native_legacy_start_result __attribute__((weak_import));
extern volatile uint32_t native_legacy_transfer_calls __attribute__((weak_import));
extern volatile uint32_t native_legacy_frame_count __attribute__((weak_import));
extern volatile uint32_t native_legacy_surface_found __attribute__((weak_import));
extern volatile uint32_t native_legacy_dt_attached __attribute__((weak_import));
extern volatile uint32_t native_legacy_probe_match __attribute__((weak_import));
extern volatile uint32_t native_legacy_pm_stage __attribute__((weak_import));
extern volatile uint32_t native_legacy_client_calls __attribute__((weak_import));
extern volatile int native_legacy_client_pid __attribute__((weak_import));
extern volatile int native_legacy_client_status __attribute__((weak_import));
extern volatile uint32_t native_legacy_swap_validation_calls __attribute__((weak_import));
extern volatile uint32_t native_legacy_swap_accepted_count __attribute__((weak_import));
extern volatile uint32_t native_legacy_swap_rejected_count __attribute__((weak_import));
extern volatile uint32_t native_legacy_rej_reason __attribute__((weak_import));
extern volatile uint64_t native_legacy_vsync_sent __attribute__((weak_import));
extern volatile uint64_t native_legacy_vsync_arms __attribute__((weak_import));
extern volatile int native_legacy_apple_display_attached __attribute__((weak_import));
extern volatile int native_legacy_apple_display_kext __attribute__((weak_import));
extern volatile int pipa_software_aes_state __attribute__((weak_import));
extern volatile int pipa_ethernet_state __attribute__((weak_import));
extern volatile uint64_t pipa_swpac_el0_traps __attribute__((weak_import));
extern volatile uint64_t pipa_swpac_patched __attribute__((weak_import));
extern volatile uint32_t native_swpac_patcher_stats[18] __attribute__((weak_import));
extern volatile uint32_t native_aks_opens __attribute__((weak_import));
extern volatile uint32_t native_aks_calls __attribute__((weak_import));
extern volatile uint32_t dby_gpu_stage;
extern volatile uint32_t native_gpu_step __attribute__((weak_import));
extern int32_t native_gpu_zap[16] __attribute__((weak_import));
extern uint32_t native_gpu_publish[16] __attribute__((weak_import));
extern int PE_parse_boot_argn(const char *arg_string, void *arg_ptr, int max_len);
extern volatile uint32_t native_legacy_formats[10] __attribute__((weak_import));
extern volatile uint32_t native_adreno_mount_fail[4] __attribute__((weak_import));
extern void dby_reopen_console_for_diag(void) __attribute__((weak_import));
#else
static void dby_diag_host_emit(const char *line);
#define DBY_DIAG_EMIT(line) dby_diag_host_emit(line)
#endif

#ifndef DBY_DIAG_EMIT
#include "QcomXnuUsbDebug/include/QcomXnuUsbDebug.h"
int dby_usb_ready;
static char dby_usb_state[192];
void boot_progress_persist(const char *,uint32_t);
void boot_progress_persist(const char *s,uint32_t color) {
  (void)color;
  if(!s)return;
  unsigned n=0;
  while(n+1<sizeof(dby_usb_state) && s[n]){dby_usb_state[n]=s[n];n++;}
  dby_usb_state[n]=0;
}
// One reporter. dby_diag_lock protects routing only while a snapshot is built.
// The reporter thread alone owns the pending bytes and retries after unlock.
static char report38[131072];
static unsigned staged38,read38,retry38,partial38,full38,busy38,first38,clip38,stream38;
static int batching38;
static size_t submit38(const char *p,size_t n){
    if(!batching38){
        size_t accepted=qcom_usb_debug_enqueue(p,n);
        if(accepted!=n)__atomic_fetch_add(&stream38,1u,__ATOMIC_RELAXED);
        return accepted;
    }
    if(n>sizeof(report38)-staged38){
        ++full38;
        if(!first38)first38=1;
        return 0;
    }
    __builtin_memcpy(report38+staged38,p,n);
    staged38+=(unsigned)n;
    return n;
}
int dby38_flush(void);
int dby38_flush(void){
    while(read38<staged38){
        unsigned end=staged38;
        if(end-read38>2048)end=read38+2048;
        while(end>read38 && report38[end-1]!='\n')--end;
        if(end==read38)__builtin_trap(); // internal record length <=241
        const unsigned count=end-read38;
        size_t n=qcom_usb_debug_enqueue(report38+read38,count);
        if(n>count)__builtin_trap();
        read38+=(unsigned)n;
        if(n!=count){
            ++retry38;
            if(n)++partial38;
            if(!first38)first38=n?3:2;
            return 0; // not drained, preserve exact suffix for next worker tick
        }
    }
    staged38=read38=0;
    return 1;
}
static void dby_usb_line(const char *s) {
  char row[241];
  size_t n=0;
  while(n<240 && s[n]) { row[n]=s[n]; ++n; }
  row[n++]='\n';
  if(n==241 && s[240])__atomic_fetch_add(&clip38,1u,__ATOMIC_RELAXED);
  (void)submit38(row,n);
}
#define DBY_DIAG_EMIT(line) do {if(dby_usb_ready)dby_usb_line(line);else printf("%s\n", (line));}while(0)
#endif

enum {
  DBY_DIAG_MAX_NAMES = 32,
  DBY_DIAG_NAME_LEN = 25,
  DBY_DIAG_MAX_EXIT_LINES = 120,
  DBY_DIAG_MAX_STAT_LINES = 80,
  DBY_DIAG_MAX_EXEC_PER_MILESTONE = 3,
  DBY_DIAG_STAT_INTERVAL = 25
};

struct dby_exit_slot {
  char name[DBY_DIAG_NAME_LEN];
  unsigned count;
  int last_status;
};

struct dby_milestone_slot {
  const char *name;
  unsigned count;
};

struct dby_proc_track {
  unsigned exec_cnt;
  unsigned exit_cnt;
  int last_sig;
  int last_rc;
  unsigned last_ns;
};


static unsigned dby_ws_ok, dby_ws_rejected, dby_ws_ends;

int dby_ws_pid;
#ifndef DBY_BOOT_DIAG_HOST_TEST
static char dby_peers[150];
static char dby_sync_line[160];
static char dby_xpc_line[160];
static char dby_syncbt0_line[160];
static char dby_syncbt1_line[160];
#endif
static unsigned dby_time_s, dby_busy, dby_events[11], dby_status[11];
static char dby_hist[6][32];
static unsigned dby_hist_count;
static unsigned dby_nt_ok,dby_nt_bad,dby_nt_calls,dby_nt_last,dby_nt_other;
static unsigned dby_fails[6],dby_fail_index;
static char dby_labels[12][40];
static int dby_event_lock;
void dby_io_event(unsigned kind,const char *name,unsigned status);
void dby_io_event(unsigned kind,const char *name,unsigned status) {
  if(kind==11 || kind==12){
    __atomic_fetch_add(&dby_nt_calls,1,__ATOMIC_RELAXED);
    __atomic_store_n(&dby_nt_last,status,__ATOMIC_RELAXED);
    if(status<12)__atomic_fetch_or(kind==11?&dby_nt_ok:&dby_nt_bad,1u<<status,__ATOMIC_RELAXED);
    else __atomic_fetch_add(&dby_nt_other,1,__ATOMIC_RELAXED);
    return;
  }
  if(kind==9){
    unsigned j=__atomic_fetch_add(&dby_fail_index,1,__ATOMIC_RELAXED);
    if(j<6)__atomic_store_n(&dby_fails[j],status,__ATOMIC_RELAXED);
  }
  if(kind>=11)return;
  __atomic_fetch_add(&dby_events[kind],1,__ATOMIC_RELAXED);
  __atomic_store_n(&dby_status[kind],status,__ATOMIC_RELAXED);
  if(!name || __atomic_exchange_n(&dby_event_lock,1,__ATOMIC_ACQUIRE))return;
  unsigned i=0;
  while(i<39 && name[i]){
    char ch=(name[i]>=32 && name[i]<127)?name[i]:'?';
    dby_labels[kind][i]=ch;
    if(kind==1 && status)dby_labels[11][i]=ch;
    ++i;
  }
  dby_labels[kind][i]=0;
  if(kind==1 && status)dby_labels[11][i]=0;
  if(kind==1 && dby_hist_count<6){
    char *out=dby_hist[dby_hist_count++];
    snprintf(out,32,"%.21s/%x",dby_labels[1],status);
  }
  __atomic_store_n(&dby_event_lock,0,__ATOMIC_RELEASE);
}
static void dby_io_print(void) {
  char buf[232];
  if(__atomic_exchange_n(&dby_event_lock,1,__ATOMIC_ACQUIRE))return;
  snprintf(buf,sizeof buf,"DBY-U39 PATH: %s %s %s %s %s %s",dby_hist[0],dby_hist[1],dby_hist[2],dby_hist[3],dby_hist[4],dby_hist[5]);
  __atomic_store_n(&dby_event_lock,0,__ATOMIC_RELEASE);
  DBY_DIAG_EMIT(buf);
  if(__atomic_exchange_n(&dby_event_lock,1,__ATOMIC_ACQUIRE))return;
  snprintf(buf,sizeof buf,"DBY-U39 CALL: in=%u out=%u last=%.39s/%u/%x fail=%u/%.39s/%u/%x",
    dby_events[7],dby_events[8],dby_labels[7],dby_status[7],dby_status[8],
    dby_events[9],dby_labels[9],dby_status[9],dby_status[10]);
  __atomic_store_n(&dby_event_lock,0,__ATOMIC_RELEASE);
  DBY_DIAG_EMIT(buf);
  if(__atomic_exchange_n(&dby_event_lock,1,__ATOMIC_ACQUIRE))return;
  snprintf(buf,sizeof buf,"DBY-U39 FIND: list=%u/%.39s one=%u/%.39s/%x miss=%.39s note=%u/%.39s",
     dby_events[0],dby_labels[0],dby_events[1],dby_labels[1],dby_status[1],dby_labels[11],dby_events[2],dby_labels[2]);
  __atomic_store_n(&dby_event_lock,0,__ATOMIC_RELEASE);
  DBY_DIAG_EMIT(buf);
  if(__atomic_exchange_n(&dby_event_lock,1,__ATOMIC_ACQUIRE))return;
  snprintf(buf,sizeof buf,"DBY-U39 WAIT: sec=%u busy=%u quiet=%u/%u/%.39s/%u/%x open=%u/%u/%.39s/%x/%x",
    dby_time_s,dby_busy,dby_events[3],dby_events[4],dby_labels[3],dby_status[3],dby_status[4],
    dby_events[5],dby_events[6],dby_labels[5],dby_status[5],dby_status[6]);
  __atomic_store_n(&dby_event_lock,0,__ATOMIC_RELEASE);
  DBY_DIAG_EMIT(buf);
}

static int dby_lw_pid, dby_ws_exit_pid,dby_clk_pid;
#ifndef DBY_BOOT_DIAG_HOST_TEST
struct NativeAdrenoMetalDiag {
    uint32_t opens, busy, bad, closes, reports, property_reads, foreign_opens, foreign_type, name_reads, calls, last_selector, last_status, ext_entries, ext_selector, ext_status, ext_in, ext_out, tunnel_calls, probes, sel_bits[8], mb_maps, mb_calls, marks_total, marks[16], chk_macf, chk_res, chk_type, type_pass_lo, type_pass_hi, attach_status, inflight, inflight_since_calls, forced_unmaps;
    char opener[3][17];      /* process names of the latest connections, newest first */
    char reader[3][17];      /* process names that read a registry property of the accelerator, newest first */
    char name_reader[17];    /* latest process that read MetalPluginName specifically */
    char starter[3][17];     /* processes that sent plugin marker 1 (the plugin's initWithAcceleratorPort: started), newest first */
    char report[64];         /* the plugin's own result line (SetMetadata text), latest */
    char report2[64];        /* the plugin's Turnip-phase line (text starting "T " or "W "), latest */
    uint32_t grants;         /* opens granted to the render server by this driver in place of the sandbox verdict (the view in GpuPowerProbe.cpp ends before this) */
};
struct NativeAdrenoClientRecord {char name[20]; uint32_t opens, refused, closes, slot, peak_mib, last_refusal;};
struct NativeAdrenoAskerRecord {char name[20]; uint32_t reads;};
extern struct NativeAdrenoMetalDiag native_adreno_metal_diag;
extern struct NativeAdrenoClientRecord native_adreno_client_log[8];
extern struct NativeAdrenoAskerRecord native_adreno_metal_askers[12];
extern volatile uint32_t native_adreno_method_stats[24][4];
extern volatile uint32_t dby_gpu_live[4];
extern char dby_fb_owner[20];
extern volatile uint32_t native_legacy_client_type;
#endif
static int dby_diag_lock;
static int dby_ws_crash_busy;
static int dby_ws_crash_locked;
static int dby_ws_crash_ready;
static char dby_ws_crash_bt[224];
static char dby_ws_crash_msg[224];
static unsigned dby_exit_lines;
static unsigned dby_stat_lines;
static unsigned dby_abnormal_total;
static struct dby_exit_slot dby_exit_slots[DBY_DIAG_MAX_NAMES];
static struct dby_proc_track dby_ws_track;
static struct dby_proc_track dby_lw_track;
static struct dby_proc_track dby_fnd_track;
static struct dby_proc_track dby_dck_track;
static struct dby_proc_track dby_wm_track;
static struct dby_proc_track dby_wp_track;
static struct dby_proc_track dby_sec_track;
static struct dby_proc_track dby_ui_track;
static struct dby_proc_track dby_sa_track;
static struct dby_proc_track dby_od_track;
static char dby_recent_exits[10][120];
static unsigned dby_recent_exit_idx;

static int dby_str_eq(const char *a, const char *b);
static unsigned dby24_life[3][4];
static void dby24_event(const char *name,int pid,unsigned exit_event){
    unsigned k=dby_str_eq(name,"WindowServer")?0:dby_str_eq(name,"Finder")?1:dby_str_eq(name,"Dock")?2:3;
    if(k>=3)return;
    __atomic_store_n(&dby24_life[k][exit_event+2],(unsigned)pid,__ATOMIC_RELAXED);
    __atomic_fetch_add(&dby24_life[k][exit_event],1u,__ATOMIC_RELAXED);
}

static struct dby_proc_track *dby_find_extra_track(const char *name)
{
  if (dby_str_eq(name, "Finder")) return &dby_fnd_track;
  if (dby_str_eq(name, "Dock")) return &dby_dck_track;
  if (dby_str_eq(name, "WindowManager")) return &dby_wm_track;
  if (dby_str_eq(name, "WallpaperAgent")) return &dby_wp_track;
  if (dby_str_eq(name, "SecurityAgent")) return &dby_sec_track;
  if (dby_str_eq(name, "SystemUIServer")) return &dby_ui_track;
  if (dby_str_eq(name, "Setup Assistant")) return &dby_sa_track;
  if (dby_str_eq(name, "opendirectoryd")) return &dby_od_track;
  return (struct dby_proc_track *)0;
}
static struct dby_milestone_slot dby_milestones[] = {
  {"WindowServer", 0},
  {"loginwindow", 0},
  {"Setup Assistant", 0},
  {"Finder", 0},
  {"Dock", 0},
  {"apfs_boot_util", 0},
  {"launchd", 0},
};

static void dby_sanitize_name(const char *src, char out[DBY_DIAG_NAME_LEN])
{
  size_t i = 0;
  if (src) {
    while (i + 1 < DBY_DIAG_NAME_LEN && src[i] != '\0') {
      unsigned char c = (unsigned char)src[i];
      out[i] = (c >= 0x20u && c <= 0x7eu) ? (char)c : '?';
      ++i;
    }
  }
  if (i == 0) {
    out[0] = '?';
    i = 1;
  }
  out[i] = '\0';
}

static int dby_str_eq(const char *a, const char *b)
{
  size_t i = 0;
  while (a[i] != '\0' && b[i] != '\0') {
    if (a[i] != b[i]) {
      return 0;
    }
    ++i;
  }
  return a[i] == '\0' && b[i] == '\0';
}

static int dby_should_log_repeat(unsigned count)
{
  if (count <= 3u || count == 5u) {
    return 1;
  }
  unsigned p = 10u;
  while (p <= count) {
    if (count == p || count == p * 2u || count == p * 5u) {
      return 1;
    }
    if (p > 10000000u) {
      break;
    }
    p *= 10u;
  }
  return 0;
}

static void dby_copy_name(char dst[DBY_DIAG_NAME_LEN], const char *src)
{
  size_t i = 0;
  while (i + 1 < DBY_DIAG_NAME_LEN && src[i] != '\0') {
    dst[i] = src[i];
    ++i;
  }
  dst[i] = '\0';
}

static void dby_emit_ws_crash_lines(void)
{
  if (!__atomic_load_n(&dby_ws_crash_ready, __ATOMIC_ACQUIRE)) {
    return;
  }
  char line[256];
  if (dby_ws_crash_bt[0] != '\0') {
    snprintf(line, sizeof(line), "DBY-U39 WSB: %s", dby_ws_crash_bt);
    DBY_DIAG_EMIT(line);
  }
  if (dby_ws_crash_msg[0] != '\0') {
    snprintf(line, sizeof(line), "DBY-U39 WSM: %s", dby_ws_crash_msg);
    DBY_DIAG_EMIT(line);
  }
}

static void dby_emit_stat_line(void)
{
  char line[192];
  char ws_line[224];
#ifndef DBY_BOOT_DIAG_HOST_TEST
  unsigned disp_stage = &native_legacy_stage ? (unsigned)native_legacy_stage : 0u;
  int disp_start = &native_legacy_start_result ? native_legacy_start_result : -1;
  unsigned disp_xfer = &native_legacy_transfer_calls ? (unsigned)native_legacy_transfer_calls : 0u;
  unsigned disp_frm = &native_legacy_frame_count ? (unsigned)native_legacy_frame_count : 0u;
  unsigned ds_sf = &native_legacy_surface_found ? (unsigned)native_legacy_surface_found : 0u;
  unsigned ds_dt = &native_legacy_dt_attached ? (unsigned)native_legacy_dt_attached : 0u;
  unsigned ds_pm = &native_legacy_probe_match ? (unsigned)native_legacy_probe_match : 0u;
  unsigned ds_pmst = &native_legacy_pm_stage ? (unsigned)native_legacy_pm_stage : 0u;
  unsigned cli_c = &native_legacy_client_calls ? (unsigned)native_legacy_client_calls : 0u;
  int cli_p = &native_legacy_client_pid ? native_legacy_client_pid : 0;
  unsigned cli_s = &native_legacy_client_status ? (unsigned)native_legacy_client_status : 0xffffffffu;
  unsigned swp_v = &native_legacy_swap_validation_calls ? (unsigned)native_legacy_swap_validation_calls : 0u;
  unsigned swp_a = &native_legacy_swap_accepted_count ? (unsigned)native_legacy_swap_accepted_count : 0u;
  unsigned swp_r = &native_legacy_swap_rejected_count ? (unsigned)native_legacy_swap_rejected_count : 0u;
  unsigned swp_rsn = &native_legacy_rej_reason ? (unsigned)native_legacy_rej_reason : 0u;
  unsigned long long vs_s = &native_legacy_vsync_sent ? (unsigned long long)native_legacy_vsync_sent : 0ULL;
  unsigned long long vs_a = &native_legacy_vsync_arms ? (unsigned long long)native_legacy_vsync_arms : 0ULL;
  int ad_att = &native_legacy_apple_display_attached ? native_legacy_apple_display_attached : -1;
  int ad_kx = &native_legacy_apple_display_kext ? native_legacy_apple_display_kext : -1;
  int aes_st = &pipa_software_aes_state ? pipa_software_aes_state : -99;
  int eth_st = &pipa_ethernet_state ? pipa_ethernet_state : -99;
  unsigned long long sw_el0 = &pipa_swpac_el0_traps ? (unsigned long long)pipa_swpac_el0_traps : 0ULL;
  unsigned long long sw_pat = &pipa_swpac_patched ? (unsigned long long)pipa_swpac_patched : 0ULL;
  unsigned sw_fcs = &native_swpac_patcher_stats[0] ? (unsigned)native_swpac_patcher_stats[11] : 0u;
  unsigned aks_o = &native_aks_opens ? (unsigned)native_aks_opens : 0u;
  unsigned aks_c = &native_aks_calls ? (unsigned)native_aks_calls : 0u;
  snprintf(line, sizeof(line),
           "DBY-U39 STAT: disp=%u/%d/%u/%u ds=%u/%u/%u/%u aes=%d eth=%d swpac=%llu/%llu/%u aks=%u/%u",
           disp_stage, disp_start, disp_xfer, disp_frm,
           ds_sf, ds_dt, ds_pm, ds_pmst,
           aes_st, eth_st, sw_el0, sw_pat, sw_fcs, aks_o, aks_c);
  snprintf(ws_line, sizeof(ws_line),
           "DBY-U39 WS: ws=%u/%u/%d/%d/%u lw=%u/%u/%d/%d cli=%u/%d/%x swp=%u/%u/%u/%u vs=%llu/%llu ad=%d/%d",
           dby_ws_track.exec_cnt, dby_ws_track.exit_cnt, dby_ws_track.last_sig, dby_ws_track.last_rc, dby_ws_track.last_ns,
           dby_lw_track.exec_cnt, dby_lw_track.exit_cnt, dby_lw_track.last_sig, dby_lw_track.last_rc,
           cli_c, cli_p, cli_s, swp_v, swp_a, swp_r, swp_rsn, vs_s, vs_a, ad_att, ad_kx);
#else
  snprintf(line, sizeof(line),
           "DBY-U39 STAT: disp=0/-1/0/0 ds=0/0/0/0 aes=0 eth=0 swpac=0/0/0 aks=0/0");
  snprintf(ws_line, sizeof(ws_line),
           "DBY-U39 WS: ws=%u/%u/%d/%d/%u lw=%u/%u/%d/%d cli=0/0/ffffffff swp=0/0/0/0 vs=0/0 ad=-1/-1",
           dby_ws_track.exec_cnt, dby_ws_track.exit_cnt, dby_ws_track.last_sig, dby_ws_track.last_rc, dby_ws_track.last_ns,
           dby_lw_track.exec_cnt, dby_lw_track.exit_cnt, dby_lw_track.last_sig, dby_lw_track.last_rc);
#endif
  DBY_DIAG_EMIT(line);
  DBY_DIAG_EMIT(ws_line);
#ifndef DBY_BOOT_DIAG_HOST_TEST
  {
    char gpu_line[160];
    uint32_t gst = (&native_gpu_step) ? native_gpu_step : 0u;
    int32_t z0 = (&native_gpu_zap) ? native_gpu_zap[0] : 0;
    int32_t z1 = (&native_gpu_zap) ? native_gpu_zap[1] : 0;
    int32_t z3 = (&native_gpu_zap) ? native_gpu_zap[3] : 0;
    int32_t z5 = (&native_gpu_zap) ? native_gpu_zap[5] : 0;
    int32_t z14 = (&native_gpu_zap) ? native_gpu_zap[14] : 0;
    uint32_t p0 = (&native_gpu_publish) ? native_gpu_publish[0] : 0u;
    uint32_t p8 = (&native_gpu_publish) ? native_gpu_publish[8] : 0u;
    uint32_t p9 = (&native_gpu_publish) ? native_gpu_publish[9] : 0u;
    snprintf(gpu_line, sizeof(gpu_line),
             "DBY-U39 GPU: ok=%u st=%u zap=%d/%d/%d/%d/%d pub=%u/%u/%u",
             dby_gpu_stage, gst, z0, z1, z3, z5, z14, p0, p8, p9);
    DBY_DIAG_EMIT(gpu_line);
    extern volatile int native_gpu_addon_files;
    extern volatile int native_gpu_addon_written;
    extern volatile int native_gpu_addon_same;
    extern volatile int native_gpu_addon_failed;
    extern volatile int native_gpu_addon_error;
    extern volatile int native_gpu_addon_stage;
    extern volatile int native_gpu_addon_status;
    extern volatile int native_gpu_bundle_system_view;
    extern volatile int native_gpu_bundle_protect_error;
    snprintf(gpu_line, sizeof(gpu_line), "DBY-U39 METAL: files=%d/%d/%d/%d err=%d stage=%d/%d view=%d protectErr=%d",
             native_gpu_addon_files, native_gpu_addon_written, native_gpu_addon_same, native_gpu_addon_failed, native_gpu_addon_error, native_gpu_addon_stage, native_gpu_addon_status, native_gpu_bundle_system_view, native_gpu_bundle_protect_error);
    DBY_DIAG_EMIT(gpu_line);

    struct NativeAdrenoMetalDiag *dm=&native_adreno_metal_diag;
    unsigned reads=0,opens=0,refused=0,closed=0,why=0;
    for(unsigned i=0;i<12;i++){
      struct NativeAdrenoAskerRecord *a=&native_adreno_metal_askers[i];
      if(dby_str_eq(a->name,"WindowServer"))reads=a->reads;
    }
    for(unsigned i=0;i<8;i++){
      struct NativeAdrenoClientRecord *c=&native_adreno_client_log[i];
      if(dby_str_eq(c->name,"WindowServer")){
        opens=c->opens;refused=c->refused;closed=c->closes;why=c->last_refusal;
      }
    }
    snprintf(gpu_line,sizeof gpu_line,
      "DBY-U39 PROC: wsPid=%d sigOK=%u deny=%u exit=%u/%d lwPid=%d fb=%.19s/%d/%x",
      __atomic_load_n(&dby_ws_pid,__ATOMIC_RELAXED),__atomic_load_n(&dby_ws_ok,__ATOMIC_RELAXED),
      __atomic_load_n(&dby_ws_rejected,__ATOMIC_RELAXED),__atomic_load_n(&dby_ws_ends,__ATOMIC_RELAXED),
      __atomic_load_n(&dby_ws_exit_pid,__ATOMIC_RELAXED),__atomic_load_n(&dby_lw_pid,__ATOMIC_RELAXED),
      dby_fb_owner,cli_p,native_legacy_client_type);
    DBY_DIAG_EMIT(gpu_line);
    snprintf(gpu_line,sizeof gpu_line,
      "DBY-U39 AGX: wsRead=%u wsOpen=%u/%u/%u/%x allRead=%u last=%.16s init=%.16s marks=%u",
      reads,opens,refused,closed,why,dm->name_reads,dm->name_reader,dm->starter[0],dm->marks_total);
    DBY_DIAG_EMIT(gpu_line);
    unsigned requests=0,errors=0;
    for(unsigned i=5;i<=21;i+=i==5?14:2){
      requests+=native_adreno_method_stats[i][0]; errors+=native_adreno_method_stats[i][1];
    }
    snprintf(gpu_line,sizeof gpu_line,
      "DBY-U39 DRAW: api=%u/%u/%x import=%u/%u submit=%u/%u ring=%u/%u timeout=%u poison=%u",
      dm->calls,dm->last_selector,dm->last_status,native_adreno_method_stats[16][0],native_adreno_method_stats[16][1],
      requests,errors,dby_gpu_live[0],dby_gpu_live[1],dby_gpu_live[2],dby_gpu_live[3]);
    DBY_DIAG_EMIT(gpu_line);
    extern volatile unsigned dby_tick[13];
    extern unsigned dby_sched_sample[32];
    unsigned *r=dby_sched_sample;
    unsigned m=r[11];
    if(dby_xpc_line[0])DBY_DIAG_EMIT(dby_xpc_line);
    if(dby_sync_line[0])DBY_DIAG_EMIT(dby_sync_line);
    if(dby_syncbt0_line[0])DBY_DIAG_EMIT(dby_syncbt0_line);
    if(dby_syncbt1_line[0])DBY_DIAG_EMIT(dby_syncbt1_line);
    if(dby_peers[0])DBY_DIAG_EMIT(dby_peers);
    for(unsigned j=0;j<6;j+=3){
      unsigned *v=r+14+j*3;
      snprintf(gpu_line,sizeof(gpu_line),"DBY-U39 IPC%u: %u/%u/%d %u/%u/%d %u/%u/%d",
        j,v[0],v[1],(int)v[2],v[3],v[4],(int)v[5],v[6],v[7],(int)v[8]);
      DBY_DIAG_EMIT(gpu_line);
    }
    snprintf(gpu_line,sizeof(gpu_line),"DBY-U39 TASK: sec=%u pid=%u rc=%u n=%u first=%x/%u/%u run=%u wait=%u port=%u sem=%u park=%u cs=%u",
      r[12],r[13],r[0],r[1],r[2],r[3],r[4],r[5],r[6],r[7],r[8],r[9],r[10]);
    DBY_DIAG_EMIT(gpu_line);
    snprintf(gpu_line,sizeof(gpu_line),"DBY-U39 SVC: clkPid=%d time=%u/%u hid=%u surf=%u accel=%u/%u disp=%u/%u/%u err=%x type5=%u/%u/%u",
      __atomic_load_n(&dby_clk_pid,__ATOMIC_RELAXED),m&1,(m>>1)&1,(m>>2)&1,(m>>3)&1,(m>>4)&1,(m>>5)&1,(m>>6)&1,(m>>7)&1,(m>>8)&1,m>>16,
      (dby_nt_ok>>5)&1,(dby_nt_bad>>5)&1,(dby_tick[12]>>5)&1);
    DBY_DIAG_EMIT(gpu_line);
    snprintf(gpu_line,sizeof(gpu_line),"DBY-U39 NOTE: n=%u last=%u ok=%x bad=%x other=%u now=%x seen=%x failed=%u/%u/%u/%u/%u/%u",
      dby_nt_calls,dby_nt_last,dby_nt_ok,dby_nt_bad,dby_nt_other,dby_tick[11],dby_tick[12],
      dby_fails[0],dby_fails[1],dby_fails[2],dby_fails[3],dby_fails[4],dby_fails[5]);
    DBY_DIAG_EMIT(gpu_line);
    snprintf(gpu_line,sizeof(gpu_line),"DBY-U39 TICK: start=%u hz=%u poll=%u found=%u err=%u try=%u arm=%u send=%u idle=%u",
        dby_tick[4],dby_tick[10],dby_tick[6],dby_tick[7],dby_tick[8],dby_tick[9],dby_tick[0],dby_tick[1],dby_tick[2]);
    DBY_DIAG_EMIT(gpu_line);
    dby_io_print();
    if(dm->report[0] || dm->report2[0]){
      snprintf(gpu_line,sizeof gpu_line,"DBY-U39 TU: %.63s | %.63s",dm->report,dm->report2);
      DBY_DIAG_EMIT(gpu_line);
    }
  }
#endif
  dby_emit_ws_crash_lines();
  dby_stat_lines++;
}


#ifndef DBY_BOOT_DIAG_HOST_TEST
extern unsigned dby_services(void);
extern void dby_task_snapshot(int,unsigned *,unsigned *,uint64_t *,unsigned *,char *);
unsigned dby_sched_sample[32];
extern void dby_touch_status(char *,unsigned);
extern volatile uint32_t dbyPointerStats[5],native_hid_stage,native_hid_provider_used,native_hid_class_sizes[5];
extern volatile int native_hid_load_status,native_hid_matching_load_status,native_hid_input_meta_status,native_hid_input_results[8];
static void dby_input_report(char *line,unsigned cap) {
  dby_touch_status(line,cap);DBY_DIAG_EMIT(line);
  extern void dby38_touch_status(char *,unsigned);
  dby38_touch_status(line,cap);DBY_DIAG_EMIT(line);
  extern void dby38_perf_status(char *,unsigned,unsigned);
  for(unsigned pi=0;pi<5;++pi){dby38_perf_status(line,cap,pi);DBY_DIAG_EMIT(line);}
  extern uint64_t dby39_watch_stats[24];
  extern unsigned dby39_region[8],dby39_blank_stats[8],dby39_match[8],dby39_retry[4],dby39_reset_epoch,dby39_reset_ok;
  uint64_t v[24];unsigned rg[8],bl[8],ev[8],re[4];
  for(unsigned i=0;i<24;++i)v[i]=__atomic_load_n(dby39_watch_stats+i,__ATOMIC_RELAXED);
  for(unsigned i=0;i<8;++i){
     rg[i]=__atomic_load_n(dby39_region+i,__ATOMIC_RELAXED);
     bl[i]=__atomic_load_n(dby39_blank_stats+i,__ATOMIC_RELAXED);
     ev[i]=__atomic_load_n(dby39_match+i,__ATOMIC_RELAXED);
  }
  for(unsigned i=0;i<4;++i)re[i]=__atomic_load_n(dby39_retry+i,__ATOMIC_RELAXED);
  snprintf(line,cap,"DBY-U39 WATCH: n=%llu lock=%llu invalid=%llu active=%llu check=%llu maxUs=%llu id=%llu bad=%llu first=%llx",
    v[0],v[1],v[2],v[3],v[4],v[5],v[6],v[7],v[8]);DBY_DIAG_EMIT(line);
  snprintf(line,cap,"DBY-U39 ROOM: full=%llu ok=%llu sleep=%llu us=%llu busy=%llu int=%llu bad=%llu",
    v[9],v[10],v[11],v[12],v[13],v[14],v[15]);DBY_DIAG_EMIT(line);
  snprintf(line,cap,"DBY-U39 RECOVER: tlb=%llu kick=%llu drain=%llu restart=%llu err=%llu first=%llx sense=%llu live=%llu epoch=%u ok=%u",
    v[16],v[17],v[18],v[19],v[20],v[21],v[22],v[23],__atomic_load_n(&dby39_reset_epoch,__ATOMIC_ACQUIRE),__atomic_load_n(&dby39_reset_ok,__ATOMIC_ACQUIRE));DBY_DIAG_EMIT(line);
  snprintf(line,cap,"DBY-U39 REDRAW: offered=%u failed=%u first=%u done=%u cancelled=%u suppressed=%u",
    re[0],re[1],re[2],re[3],ev[0],ev[1]);DBY_DIAG_EMIT(line);
  snprintf(line,cap,"DBY-U39 BLANK: n=%u defer=%u offer=%u fail=%u first=%u status=%x done=%u lost=%u",
    bl[0],bl[1],bl[2],bl[3],bl[4],bl[5],bl[6],bl[7]);DBY_DIAG_EMIT(line);
  snprintf(line,cap,"DBY-U39 MATCH: bad=%u missing=%u overwritten=%u first=%x offerMiss=%u doneMiss=%u",
    ev[2],ev[3],ev[4],ev[5],ev[6],ev[7]);DBY_DIAG_EMIT(line);
  snprintf(line,cap,"DBY-U39 REGION: high=%u large=%u large128=%u small=%u map=%u fail=%u first=%x refuse=%u",
    rg[0],rg[1],rg[2],rg[3],rg[4],rg[5],rg[6],rg[7]);DBY_DIAG_EMIT(line);
  snprintf(line,cap,"DBY-U39 HID: stage=%u load=%x match=%x provider=%u size=%u meta=%x start=%x cb=%u finger=%u pressed=%u released=%u fail=%u last=%x",
     native_hid_stage,native_hid_load_status,native_hid_matching_load_status,native_hid_provider_used,native_hid_class_sizes[4],native_hid_input_meta_status,native_hid_input_results[2],
     dbyPointerStats[0],dbyPointerStats[1],dbyPointerStats[2],dbyPointerStats[3],dbyPointerStats[4],native_hid_input_results[6]);
  DBY_DIAG_EMIT(line);
}
static void dby_emit_post_gpu_report(unsigned sec)
{
  char line[192];
  snprintf(line, sizeof(line), "=== DBY-U39 POST-GPU REPORT sec=%u ===", sec);
  DBY_DIAG_EMIT(line);
#ifndef DBY_BOOT_DIAG_HOST_TEST
  if(dby_usb_state[0]) DBY_DIAG_EMIT(dby_usb_state);
#endif
  dby_input_report(line,sizeof line);
#ifndef DBY_BOOT_DIAG_HOST_TEST
  extern uint64_t dby26_damage[6];
  extern unsigned dby26_skip[4];
  extern unsigned dby32_stats[6];
  unsigned rot32[6];
  for(unsigned k=0;k<6;k++)rot32[k]=__atomic_load_n(dby32_stats+k,__ATOMIC_RELAXED);
  snprintf(line,sizeof line,"DBY-U39 ROTGPU: wait=%u legacy=%u offered=%u ok=%u fail=%u shotErr=%u",rot32[0],rot32[1],rot32[2],rot32[3],rot32[4],rot32[5]);
  DBY_DIAG_EMIT(line);
  extern unsigned dby34_flip[16];
  unsigned v34[16];
  for(unsigned i=0;i<16;++i)v34[i]=__atomic_load_n(dby34_flip+i,__ATOMIC_ACQUIRE);
  snprintf(line,sizeof line,"DBY-U39 FLIP: init=%u pair=%u skip=%u why=%u sent=%u latch=%u retire=%u front=%u err=%u first=%u last=%u",
      v34[0],v34[1],v34[2],v34[3],v34[4],v34[5],v34[6],v34[7],v34[8],v34[9],v34[13]);
  DBY_DIAG_EMIT(line);
  snprintf(line,sizeof line,"DBY-U39 CB4: ctl=%x fsr=%x geom=%u us=%u bad=%u",v34[10],v34[11],v34[12],v34[14],v34[15]);
  DBY_DIAG_EMIT(line);
  extern unsigned dby35_guard[9],dby35_vaCount;
  extern uint64_t dby35_trace[17];
  extern char dby35_vaLines[8][192];
  unsigned guard[9];
  for(unsigned i=0;i<9;i++)guard[i]=__atomic_load_n(dby35_guard+i,__ATOMIC_ACQUIRE);
  snprintf(line,sizeof line,"DBY-U39 HOLD: owned=%u stop=%u why=%u gpu=%u exit=%u cpu=%u first=%u deny=%u close=%u",
      guard[0],guard[1],guard[2],guard[3],guard[4],guard[5],guard[6],guard[7],guard[8]);
  DBY_DIAG_EMIT(line);
  unsigned long long dt[17];
  for(unsigned i=0;i<17;i++)dt[i]=__atomic_load_n(dby35_trace+i,__ATOMIC_ACQUIRE);
  if((dt[0]&1) || dt[0]!=__atomic_load_n(dby35_trace,__ATOMIC_ACQUIRE)){
      snprintf(line,sizeof line,"DBY-U39 PHASE: busy=1");
      DBY_DIAG_EMIT(line);
  }else{
      snprintf(line,sizeof line,"DBY-U39 PHASE: q=%llu gpu=%llu send=%llu clear=%llu i1=%llu i2=%llu addr=%llu free=%llu next=%llu",
          dt[1],dt[2],dt[3],dt[4],dt[5],dt[6],dt[7],dt[8],dt[9]);
      DBY_DIAG_EMIT(line);
      snprintf(line,sizeof line,"DBY-U39 SUM: q=%llu prep=%llu clear=%llu i1=%llu i2=%llu addr=%llu free=%llu gap=%llu",
          dt[1],dt[10],dt[11],dt[12],dt[13],dt[14],dt[15],dt[16]);
      DBY_DIAG_EMIT(line);
  }
  unsigned count35=__atomic_load_n(&dby35_vaCount,__ATOMIC_ACQUIRE);
  for(unsigned i=0;i<count35 && i<8;i++)DBY_DIAG_EMIT(dby35_vaLines[i]);
  if(count35>8){
      snprintf(line,sizeof line,"DBY-U39 VADROP: n=%u",count35-8);
      DBY_DIAG_EMIT(line);
  }
  extern unsigned dby34_route[80],dby34_fast,dby34_idle;
  extern volatile uint64_t native_legacy_gop_physical;
  unsigned *r34=dby34_route;
  unsigned state34=__atomic_load_n(r34,__ATOMIC_ACQUIRE);
  snprintf(line,sizeof line,"DBY-U39 POLL: fast=%u idle=%u route=%u gop=%llx",
      __atomic_load_n(&dby34_fast,__ATOMIC_RELAXED),__atomic_load_n(&dby34_idle,__ATOMIC_RELAXED),
      state34,(unsigned long long)native_legacy_gop_physical);
  DBY_DIAG_EMIT(line);
  if(state34){
    for(unsigned k=0;k<80;k+=8){
      unsigned *v=r34+k;
      snprintf(line,sizeof line,"DBY-U39 DPU: offset=%u %x %x %x %x %x %x %x %x",k,v[0],v[1],v[2],v[3],v[4],v[5],v[6],v[7]);
      DBY_DIAG_EMIT(line);
    }
  }
  extern uint64_t dby33_stage[9];
  extern uint64_t dby37_pixels[10];
  unsigned long long px[10];
  for(unsigned i=0;i<10;++i)px[i]=__atomic_load_n(dby37_pixels+i,__ATOMIC_ACQUIRE);
  snprintf(line,sizeof line,"DBY-U39 PIX: n=%llu same=%llu bad=%llu unstable=%llu",px[0],px[1],px[2],px[3]);
  DBY_DIAG_EMIT(line);
  snprintf(line,sizeof line,"DBY-U39 PAGE: err=%llu first=%llu a=%llu b=%llu seq=%llu invalid=%llu",
      px[4],px[5],px[6],px[7],px[8],px[9]);
  DBY_DIAG_EMIT(line);
  uint64_t sample33[9];
  for(unsigned k=0;k<9;k++)sample33[k]=__atomic_load_n(dby33_stage+k,__ATOMIC_ACQUIRE);
  __atomic_thread_fence(__ATOMIC_ACQUIRE);
  if((sample33[0]&1) || sample33[0]!=__atomic_load_n(dby33_stage,__ATOMIC_ACQUIRE))
    snprintf(line,sizeof line,"DBY-U39 TILE: busy=1");
  else
    snprintf(line,sizeof line,"DBY-U39 TILE: t=%llu s=%llu p=%llu e=%llu c=%llu w=%llu q=%llu bad=%llu",
      (unsigned long long)sample33[1],(unsigned long long)sample33[2],(unsigned long long)sample33[3],
      (unsigned long long)sample33[4],(unsigned long long)sample33[5],(unsigned long long)sample33[6],
      (unsigned long long)sample33[7],(unsigned long long)sample33[8]);
  DBY_DIAG_EMIT(line);
  // One report writer. Keep U29 cumulative counters available independently.
  extern uint64_t dby31_end(unsigned *);
  extern int dby31_get(uint64_t,uint64_t *,unsigned *);
  static uint64_t next31;
  static unsigned tx31;
  unsigned lost31;
  uint64_t end31=dby31_end(&lost31);
  if(end31-next31>2048)next31=end31-2048;
  while(next31<end31){
    unsigned at=snprintf(line,sizeof line,"U31EV %llu",(unsigned long long)next31);
    for(unsigned j=0;j<5 && next31<end31;++j,++next31){
      uint64_t us;unsigned id;
      int kind=dby31_get(next31,&us,&id);
      if(kind<0)at+=snprintf(line+at,sizeof line-at," X%d",-kind);
      else at+=snprintf(line+at,sizeof line-at," %c%u@%llu",kind,id,(unsigned long long)us);
    }
    line[at++]='\n';
    if(submit38(line,at)!=at)++tx31;
  }
  snprintf(line,sizeof line,"U31END %llu %u %u",(unsigned long long)end31,lost31,tx31);
  DBY_DIAG_EMIT(line);

  uint64_t dmg[6];unsigned skip[4];
  for(unsigned i=0;i<6;++i)dmg[i]=__atomic_load_n(dby26_damage+i,__ATOMIC_RELAXED);
  for(unsigned i=0;i<4;++i)skip[i]=__atomic_load_n(dby26_skip+i,__ATOMIC_RELAXED);
  snprintf(line,sizeof line,"DBY-U39 DAMAGE: n=%u writeK=%llu savedK=%llu full=%u noMem=%u first=%u",
      (unsigned)dmg[0],(unsigned long long)(dmg[1]>>10),(unsigned long long)(dmg[2]>>10),
      (unsigned)dmg[3],(unsigned)dmg[4],(unsigned)dmg[5]);
  DBY_DIAG_EMIT(line);
  snprintf(line,sizeof line,"DBY-U39 SKIP: dpu=%u firstDpu=%u gpu=%u firstGpu=%u",skip[0],skip[1],skip[2],skip[3]);
  DBY_DIAG_EMIT(line);
  extern uint64_t dby24_stats[6][4];
  extern unsigned gr_path[8];
  extern uint64_t dby28_source[5];
  uint64_t source28[5];
  for(unsigned i=0;i<5;i++)source28[i]=__atomic_load_n(dby28_source+i,__ATOMIC_ACQUIRE);
  snprintf(line,sizeof line,"DBY-U39 MAP: n=%llu mapUs=%llu flushUs=%llu releaseUs=%llu frameKiB=%llu",
    (unsigned long long)source28[0],(unsigned long long)source28[1],(unsigned long long)source28[2],
    (unsigned long long)source28[3],(unsigned long long)(source28[4]>>10));
  DBY_DIAG_EMIT(line);
  extern uint64_t dby29_views[6];
  unsigned long long views[6];
  for(unsigned i=0;i<6;i++)views[i]=__atomic_load_n(dby29_views+i,__ATOMIC_RELAXED);
  snprintf(line,sizeof line,"DBY-U39 VIEWS: reuse=%llu new=%llu evict=%llu skip=%llu first=%llu viewKiB=%llu",
    views[0],views[1],views[2],views[3],views[4],views[5]>>10);
  DBY_DIAG_EMIT(line);
  extern uint32_t gr_alloc[12],gr_windows[7];
  extern volatile uint32_t native_adreno_window_overflow[32][3];
  unsigned tiers[7],outside=0;
  for(unsigned i=0;i<7;i++)tiers[i]=__atomic_load_n(gr_windows+i,__ATOMIC_RELAXED);
  for(unsigned i=0;i<32;i++)outside+=native_adreno_window_overflow[i][0];
  snprintf(line,sizeof line,"DBY-U39 WINDOWS: rs=%u c64=%u c32=%u peak=%u mapFail=%u rc=%x sizeMiB=%u outside=%u",
    tiers[0],tiers[1],tiers[2],tiers[3],tiers[4],tiers[5],tiers[6],outside);
  DBY_DIAG_EMIT(line);
  unsigned seq=__atomic_load_n(gr_alloc,__ATOMIC_ACQUIRE);
  if(seq && !(seq&1u)){
    unsigned snap[12]={0};
    for(unsigned j=1;j<12;j++)snap[j]=__atomic_load_n(gr_alloc+j,__ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if(seq==__atomic_load_n(gr_alloc,__ATOMIC_RELAXED)){
      snprintf(line,sizeof line,"DBY-U39 ALLOC: n=%u cause=%u active=%u freeMiB=%u largestMiB=%u holes=%u pid=%u rs=%u name=%.15s",
        seq/2,snap[1],snap[2],snap[3],snap[4],snap[5],snap[6],snap[7],(char*)(snap+8));
      DBY_DIAG_EMIT(line);
    }
  }
  extern volatile uint32_t native_gop_ready,native_legacy_gpu_fallbacks,native_legacy_gpu_last_status;
  extern volatile uint64_t native_gop_wait_stats[7],native_gop_gpu_offers,native_gop_gpu_completions,native_gop_gpu_failures,native_gop_gpu_abandoned;
  unsigned g[8];for(unsigned j=0;j<8;j++)g[j]=__atomic_load_n(gr_path+j,__ATOMIC_RELAXED);
  snprintf(line,sizeof line,"DBY-U39 PATH: rot=%u scaled=%u bypass=%u try=%u offline=%u noClient=%u busy=%u invalid=%u",
      g[0],g[1],g[2],g[3],g[4],g[5],g[6],g[7]);
  DBY_DIAG_EMIT(line);
  snprintf(line,sizeof line,"DBY-U39 GOP: ready=%u waits=%u tout=%u offer=%u ok=%u fail=%u abandon=%u fallback=%u rc=%x",
      native_gop_ready,(unsigned)native_gop_wait_stats[0],(unsigned)native_gop_wait_stats[1],(unsigned)native_gop_gpu_offers,
      (unsigned)native_gop_gpu_completions,(unsigned)native_gop_gpu_failures,(unsigned)native_gop_gpu_abandoned,
      native_legacy_gpu_fallbacks,native_legacy_gpu_last_status);
  DBY_DIAG_EMIT(line);
  extern struct GRRecord {char name[20];uint32_t type,macf,res,attach,foreign;} native_adreno_open_log[8];
  extern volatile uint32_t native_adreno_open_log_count;
  unsigned total=native_adreno_open_log_count;
  for(unsigned j=0;j<2 && j<total;j++){
     struct GRRecord *rec=native_adreno_open_log+((total-1-j)&7);
     snprintf(line,sizeof line,"DBY-U39 OPEN: n=%u name=%.19s type=%x mac=%x res=%x attach=%x foreign=%u",
         total-j,rec->name,rec->type,rec->macf,rec->res,rec->attach,rec->foreign);
     DBY_DIAG_EMIT(line);
  }
  extern unsigned dby_orientation;
  extern uint64_t dby36_role[3][11],dby36_q[3][8];
  extern uint32_t dby36_alloc[7];
  extern unsigned dby36_wake[8];
  unsigned wk36[8];
  for(unsigned j=0;j<8;j++)wk36[j]=__atomic_load_n(dby36_wake+j,__ATOMIC_RELAXED);
  snprintf(line,sizeof line,"DBY-U39 WAKE: irq=%u/%u timer=%u/%u other=%u/%u first=%u noirq=%u",
           wk36[0],wk36[1],wk36[2],wk36[3],wk36[4],wk36[5],wk36[6],wk36[7]);
  DBY_DIAG_EMIT(line);
  unsigned va36[7];
  for(unsigned j=0;j<7;j++)va36[j]=__atomic_load_n(dby36_alloc+j,__ATOMIC_RELAXED);
  snprintf(line,sizeof line,"DBY-U39 SPACE: light=%u down=%u first=%u refused=%u rsMiB=%u peakKiB=%u minMiB=%u",
           va36[0],va36[1],va36[2],va36[3],va36[4],va36[5],va36[6]);
  DBY_DIAG_EMIT(line);
  for(unsigned r=0;r<3;r++){
      unsigned long long m[11],q[8];
      for(unsigned j=0;j<11;j++)m[j]=__atomic_load_n(&dby36_role[r][j],__ATOMIC_RELAXED);
      for(unsigned j=0;j<8;j++)q[j]=__atomic_load_n(&dby36_q[r][j],__ATOMIC_RELAXED);
      snprintf(line,sizeof line,"DBY-U39 SUB: r=%u n=%llu lock=%llu run=%llu bad=%llu first=%llu q=%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu",
        r,m[0],m[1],m[2],m[3],m[10],q[0],q[1],q[2],q[3],q[4],q[5],q[6],q[7]);
      DBY_DIAG_EMIT(line);
      snprintf(line,sizeof line,"DBY-U39 FENCE: r=%u n=%llu us=%llu bad=%llu slices=%llu fast=%llu poll=%llu",
        r,m[4],m[5],m[6],m[7],m[8],m[9]);
      DBY_DIAG_EMIT(line);
  }
  extern volatile uint64_t native_adreno_wait_outer[4];
  extern char dby24_origin[2][20];
  extern int dby24_pid[2];
  extern struct Dby24Text {char name[20];char text[64];} native_adreno_client_text[4];
  for(unsigned k=0;k<6;k++){
    uint64_t *v=dby24_stats[k];
    unsigned long long n=__atomic_load_n(v,__ATOMIC_ACQUIRE);
    snprintf(line,sizeof line,"DBY-U39 PERF: k=%u n=%llu sum=%llu last=%llu max=%llu rot=%u",k,n,
       (unsigned long long)__atomic_load_n(v+1,__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(v+2,__ATOMIC_RELAXED),
       (unsigned long long)__atomic_load_n(v+3,__ATOMIC_RELAXED),__atomic_load_n(&dby_orientation,__ATOMIC_ACQUIRE));
    DBY_DIAG_EMIT(line);
  }
  snprintf(line,sizeof line,"DBY-U39 WAIT: n=%llu sum=%llu pauses=%llu max=%llu",
    (unsigned long long)native_adreno_wait_outer[0],(unsigned long long)native_adreno_wait_outer[1],
    (unsigned long long)native_adreno_wait_outer[2],(unsigned long long)native_adreno_wait_outer[3]);
  DBY_DIAG_EMIT(line);
  for(unsigned k=0;k<3;k++){
    unsigned *v=dby24_life[k];
    snprintf(line,sizeof line,"DBY-U39 LIFE: name=%s accepted=%u exits=%u pid=%u exitpid=%u",
        k==0?"WindowServer":k==1?"Finder":"Dock",__atomic_load_n(v,__ATOMIC_RELAXED),
        __atomic_load_n(v+1,__ATOMIC_RELAXED),__atomic_load_n(v+2,__ATOMIC_RELAXED),__atomic_load_n(v+3,__ATOMIC_RELAXED));
    DBY_DIAG_EMIT(line);
  }
  snprintf(line,sizeof line,"DBY-U39 SRC: raw=%.19s[%d] turnip=%.19s[%d]",dby24_origin[0],dby24_pid[0],dby24_origin[1],dby24_pid[1]);
  DBY_DIAG_EMIT(line);
  for(unsigned k=0;k<4;k++){
    if(!native_adreno_client_text[k].name[0])continue;
    snprintf(line,sizeof line,"DBY-U39 CLIENT: %.19s | %.63s",native_adreno_client_text[k].name,native_adreno_client_text[k].text);
    DBY_DIAG_EMIT(line);
  }
#endif
  unsigned swp_v = &native_legacy_swap_validation_calls ? (unsigned)native_legacy_swap_validation_calls : 0u;
  unsigned swp_a = &native_legacy_swap_accepted_count ? (unsigned)native_legacy_swap_accepted_count : 0u;
  unsigned swp_r = &native_legacy_swap_rejected_count ? (unsigned)native_legacy_swap_rejected_count : 0u;
  unsigned swp_rsn = &native_legacy_rej_reason ? (unsigned)native_legacy_rej_reason : 0u;
  unsigned long long vs_s = &native_legacy_vsync_sent ? (unsigned long long)native_legacy_vsync_sent : 0ULL;
  unsigned long long vs_a = &native_legacy_vsync_arms ? (unsigned long long)native_legacy_vsync_arms : 0ULL;

  snprintf(line, sizeof(line),
           "DBY-U39 POST: sec=%u ws=%u/%u/%d/%d lw=%u/%u/%d/%d swp=%u/%u/%u/%u vs=%llu/%llu",
           sec,
           dby_ws_track.exec_cnt, dby_ws_track.exit_cnt, dby_ws_track.last_sig, dby_ws_track.last_rc,
           dby_lw_track.exec_cnt, dby_lw_track.exit_cnt, dby_lw_track.last_sig, dby_lw_track.last_rc,
           swp_v, swp_a, swp_r, swp_rsn, vs_s, vs_a);
  DBY_DIAG_EMIT(line);

  snprintf(line, sizeof(line),
           "DBY-U39 DESK: fnd=%u/%u dck=%u/%u wm=%u/%u wp=%u/%u sec=%u/%u ui=%u/%u sa=%u/%u od=%u/%u",
           dby_fnd_track.exec_cnt, dby_fnd_track.exit_cnt,
           dby_dck_track.exec_cnt, dby_dck_track.exit_cnt,
           dby_wm_track.exec_cnt, dby_wm_track.exit_cnt,
           dby_wp_track.exec_cnt, dby_wp_track.exit_cnt,
           dby_sec_track.exec_cnt, dby_sec_track.exit_cnt,
           dby_ui_track.exec_cnt, dby_ui_track.exit_cnt,
           dby_sa_track.exec_cnt, dby_sa_track.exit_cnt,
           dby_od_track.exec_cnt, dby_od_track.exit_cnt);
  DBY_DIAG_EMIT(line);

  if (&native_legacy_formats) {
    snprintf(line, sizeof(line),
             "DBY-U39 FMT: bgra=%u cbga=%u half=%u rej=%u last=%x dpu=%u g8=%u g16=%u c8=%u c16=%u",
             (unsigned)native_legacy_formats[0], (unsigned)native_legacy_formats[1],
             (unsigned)native_legacy_formats[2], (unsigned)native_legacy_formats[3],
             (unsigned)native_legacy_formats[4], (unsigned)native_legacy_formats[5],
             (unsigned)native_legacy_formats[6], (unsigned)native_legacy_formats[7],
             (unsigned)native_legacy_formats[8], (unsigned)native_legacy_formats[9]);
  } else {
    snprintf(line, sizeof(line), "DBY-U39 FMT: unavailable");
  }
  DBY_DIAG_EMIT(line);

  struct NativeAdrenoMetalDiag *dm = &native_adreno_metal_diag;
  unsigned requests = 0u, errors = 0u;
  for (unsigned i = 5u; i <= 21u; i += (i == 5u ? 14u : 2u)) {
    requests += native_adreno_method_stats[i][0];
    errors += native_adreno_method_stats[i][1];
  }
  unsigned mf0 = &native_adreno_mount_fail ? (unsigned)native_adreno_mount_fail[0] : 0u;
  unsigned mf1 = &native_adreno_mount_fail ? (unsigned)native_adreno_mount_fail[1] : 0u;
  unsigned mf2 = &native_adreno_mount_fail ? (unsigned)native_adreno_mount_fail[2] : 0u;
  unsigned mf3 = &native_adreno_mount_fail ? (unsigned)native_adreno_mount_fail[3] : 0u;
  snprintf(line, sizeof(line),
           "DBY-U39 DRAW: api=%u/%u/%x sub=%u/%u ring=%u/%u to=%u psn=%u mf=%u/%x/%u/%u",
           dm->calls, dm->last_selector, dm->last_status,
           requests, errors,
           dby_gpu_live[0], dby_gpu_live[1], dby_gpu_live[2], dby_gpu_live[3],
           mf0, mf1, mf2, mf3);
  DBY_DIAG_EMIT(line);

  if (dm->report[0] || dm->report2[0]) {
    snprintf(line, sizeof(line), "DBY-U39 TU: %.63s | %.63s", dm->report, dm->report2);
    DBY_DIAG_EMIT(line);
  }

  for (unsigned grp = 0u; grp < 8u; grp += 4u) {
    char cli_buf[180];
    int pos = snprintf(cli_buf, sizeof(cli_buf), "DBY-U39 CLI:");
    unsigned any = 0u;
    for (unsigned j = grp; j < grp + 4u; ++j) {
      struct NativeAdrenoClientRecord *c = &native_adreno_client_log[j];
      if (!c->name[0]) continue;
      any = 1u;
      if (pos > 0 && (size_t)pos < sizeof(cli_buf)) {
        int n = snprintf(cli_buf + pos, sizeof(cli_buf) - (size_t)pos,
                         " %.12s=%u/%u/%u/%uM",
                         c->name, c->opens, c->refused, c->closes, c->peak_mib);
        if (n > 0) pos += n;
      }
    }
    if (any) DBY_DIAG_EMIT(cli_buf);
  }

  for (unsigned i = 0u; i < 10u; ++i) {
    unsigned slot = (dby_recent_exit_idx + i) % 10u;
    if (dby_recent_exits[slot][0] != '\0') {
      snprintf(line, sizeof(line), "DBY-U39 R%u: %s", i, dby_recent_exits[slot]);
      DBY_DIAG_EMIT(line);
    }
  }
  dby_emit_ws_crash_lines();
}

void dby_sample(unsigned sec,unsigned busy);
void dby_sample(unsigned sec,unsigned busy) {
  static unsigned previous;
  static int dby_keep_con = -1;
  static unsigned post_prev = 0u;
  if (dby_keep_con < 0) {
    unsigned v = 0u;
    PE_parse_boot_argn("dby-keep-con", &v, sizeof(v));
    dby_keep_con = (v == 1u) ? 1 : 0;
  }
  dby_time_s=sec;dby_busy=busy;
  if (native_legacy_frame_count || native_legacy_swap_accepted_count) {
    if (!dby_keep_con) return;
    if (sec < 120u || sec > 360u) return;
    if (!post_prev) {
      if (&dby_reopen_console_for_diag) dby_reopen_console_for_diag();
    } else if (sec < post_prev + 20u) {
      return;
    }
    post_prev = sec;
    if (__atomic_exchange_n(&dby_diag_lock, 1, __ATOMIC_ACQUIRE)) return;
    dby_emit_post_gpu_report(sec);
    __atomic_store_n(&dby_diag_lock, 0, __ATOMIC_RELEASE);
    return;
  }
  if (sec < previous + 10u || sec > 360u) return;
  unsigned snapshot[32]={0};
  unsigned sync_info[14]={0};
  uint64_t sync_bt[12]={0};
  unsigned xpc_info[6]={0};
  char xpc_svc[48]={0};
  int pid=__atomic_load_n(&dby_ws_pid,__ATOMIC_RELAXED);
  previous=sec;
  dby_task_snapshot(pid,snapshot,sync_info,sync_bt,xpc_info,xpc_svc);
  snapshot[11]=dby_services();snapshot[12]=sec;snapshot[13]=(unsigned)pid;
  extern void proc_name(int,char *,int);
  char names[6][17]={{0}};
  for(unsigned i=0;i<6;i++){
    unsigned peer=snapshot[15+i*3];
    if(peer)proc_name((int)peer,names[i],16);
  }
  char sp_name[17]={0}, hp_name[17]={0}, dp_name[17]={0};
  if(sync_info[4])proc_name((int)sync_info[4],sp_name,16);
  if(sync_info[9])proc_name((int)sync_info[9],hp_name,16);
  if(xpc_info[2])proc_name((int)xpc_info[2],dp_name,16);
  xpc_svc[47]='\0';
  char line[150]={0}, xline[160]={0}, sline[160]={0}, bt0[160]={0}, bt1[160]={0};
  snprintf(line,sizeof line,"DBY-U39 PEER: 0=%s 1=%s 2=%s 3=%s 4=%s 5=%s",names[0],names[1],names[2],names[3],names[4],names[5]);
  snprintf(xline,sizeof xline,"DBY-U39 XPC: hops=%u dst=%u/%u/%u thr=%u/%u dp=%.16s svc=%.47s",
    xpc_info[0],xpc_info[1],xpc_info[2],xpc_info[3],xpc_info[4],xpc_info[5],dp_name,xpc_svc);
  snprintf(sline,sizeof sline,"DBY-U39 SYNC: th=%u kr=%x st=%u/%u/%u m=%x snd=%u/%u/%u/%u/%d/%u sp=%.16s hp=%.16s",
    sync_info[0],sync_info[2],sync_info[3],sync_info[4],sync_info[5],sync_info[6],
    sync_info[7],sync_info[8],sync_info[9],sync_info[10],(int)sync_info[11],sync_info[12],
    sp_name,hp_name);
  snprintf(bt0,sizeof bt0,"DBY-U39 SYNCBT0: th=%u n=%u %llx %llx %llx %llx %llx %llx",
    sync_info[0],sync_info[13],
    (unsigned long long)sync_bt[0],(unsigned long long)sync_bt[1],(unsigned long long)sync_bt[2],
    (unsigned long long)sync_bt[3],(unsigned long long)sync_bt[4],(unsigned long long)sync_bt[5]);
  snprintf(bt1,sizeof bt1,"DBY-U39 SYNCBT1: %llx %llx %llx %llx %llx %llx",
    (unsigned long long)sync_bt[6],(unsigned long long)sync_bt[7],(unsigned long long)sync_bt[8],
    (unsigned long long)sync_bt[9],(unsigned long long)sync_bt[10],(unsigned long long)sync_bt[11]);
  if(__atomic_exchange_n(&dby_diag_lock,1,__ATOMIC_ACQUIRE))return;
  for(unsigned j=0;j<150;j++)dby_peers[j]=line[j];
  for(unsigned j=0;j<160;j++){dby_xpc_line[j]=xline[j];dby_sync_line[j]=sline[j];dby_syncbt0_line[j]=bt0[j];dby_syncbt1_line[j]=bt1[j];}
  for(unsigned j=0;j<32;j++)dby_sched_sample[j]=snapshot[j];
  dby_emit_stat_line();
  __atomic_store_n(&dby_diag_lock,0,__ATOMIC_RELEASE);
}
#endif

#ifdef DBY_BOOT_DIAG_HOST_TEST
static void dby_diag_reset_for_test(void)
{
  dby_diag_lock = 0;
  dby_ws_crash_busy = 0;
  dby_ws_crash_locked = 0;
  dby_ws_crash_ready = 0;
  dby_ws_crash_bt[0] = '\0';
  dby_ws_crash_msg[0] = '\0';
  dby_exit_lines = 0;
  dby_stat_lines = 0;
  dby_abnormal_total = 0;
  memset(dby_exit_slots, 0, sizeof(dby_exit_slots));
  memset(&dby_ws_track, 0, sizeof(dby_ws_track));
  memset(&dby_lw_track, 0, sizeof(dby_lw_track));
  memset(&dby_fnd_track, 0, sizeof(dby_fnd_track));
  memset(&dby_dck_track, 0, sizeof(dby_dck_track));
  memset(&dby_wm_track, 0, sizeof(dby_wm_track));
  memset(&dby_wp_track, 0, sizeof(dby_wp_track));
  memset(&dby_sec_track, 0, sizeof(dby_sec_track));
  memset(&dby_ui_track, 0, sizeof(dby_ui_track));
  memset(&dby_sa_track, 0, sizeof(dby_sa_track));
  memset(&dby_od_track, 0, sizeof(dby_od_track));
  memset(dby_recent_exits, 0, sizeof(dby_recent_exits));
  dby_recent_exit_idx = 0u;
  for (size_t i = 0; i < sizeof(dby_milestones) / sizeof(dby_milestones[0]); ++i) {
    dby_milestones[i].count = 0;
  }
}
#endif

void boot_progress_init(void);
void boot_progress_start(void);
int boot_progress_active(void);
void boot_progress_bind(uintptr_t base, unsigned width, unsigned height, unsigned pitch, unsigned format);
void boot_progress_putc(char c);
void boot_progress_stage(const char *message);
void boot_progress_irq(uint64_t pc, uint64_t cpsr, uint64_t sp);
void boot_progress_poll(void);
void boot_progress_user_breakpoint(void *state, unsigned esr);
void boot_progress_user_abort(void *state, unsigned esr, uint64_t fault_addr);
void boot_progress_critical_exit(int pid, char *name, unsigned long status);
void boot_progress_process_stage(int pid, const char *name, const char *stage);
void boot_progress_exit(int pid, const char *name, int status, unsigned exit_ns, uint64_t exit_code);
void boot_progress_panic_hook(void);

void boot_progress_init(void) {}
void boot_progress_start(void) {}
int boot_progress_active(void) { return 0; }
void boot_progress_bind(uintptr_t base, unsigned width, unsigned height, unsigned pitch, unsigned format)
{
  (void)base;
  (void)width;
  (void)height;
  (void)pitch;
  (void)format;
}
void boot_progress_putc(char c) { (void)c; }
void boot_progress_stage(const char *message) {
#ifndef DBY_BOOT_DIAG_HOST_TEST
  if(message && dby_str_eq(message,"arm_vm_init returned")){
    unsigned v=0;
    if(PE_parse_boot_argn("qcom-usb-debug",&v,sizeof(v)) && v==1)dby_usb_ready=qcom_usb_debug_init();
  }
#else
  (void)message;
#endif
}
#ifndef DBY_BOOT_DIAG_HOST_TEST
void dby_usb_report(const struct qcom_usb_debug_status *);
void dby_usb_report(const struct qcom_usb_debug_status *st){
 if(!dby_usb_ready || __atomic_exchange_n(&dby_diag_lock,1,__ATOMIC_ACQUIRE)){
    ++busy38;
    if(!first38)first38=4;
    return;
 }
 if(staged38 || read38 || batching38)__builtin_trap();
 batching38=1;
 char line[240];
 snprintf(line,sizeof line,"DBY-U39 USB: poll=%u miss=%u ack=%u refuse=%u gen=%u cfg=%u dtr=%u link=%u ep0=%u ev=%x",
          st->poll_calls,st->poll_misses,(unsigned)st->control_replies,st->tx_refused,st->rx_generation,
          st->configured,st->dtr,st->link,st->ep0,st->last_event);
 dby_usb_line(line);
 snprintf(line,sizeof line,"DBY-U39 USB: resets=%u disc=%u conn=%u setup=%u erratic=%u dup=%u stale=%u tx=%u bp=%u cont=%u",
          st->resets,st->disconnects,st->connects,st->setups,st->erratic,st->duplicates,st->stale,
          (unsigned)st->transport_pending,(unsigned)st->buffer_pending,(unsigned)st->buffer_contended);
 dby_usb_line(line);
 snprintf(line,sizeof line,"DBY-U39 EP0: flags=%x arms=%u setup=%u",st->setup_flags,st->setup_arms,st->setups);
 dby_usb_line(line);
 snprintf(line,sizeof line,"DBY-U39 RESET: n=%u priorStale=%u prev=%x flags=%x dsts=%x inactive=%u hwo=%u offline=%u closed=%u",
          st->resets,st->reset_stale,st->reset_prev,st->reset_flags,st->reset_dsts,
          st->stale_kind[0],st->stale_kind[1],st->stale_kind[2],st->stale_kind[3]);
 dby_usb_line(line);
 extern uint32_t dby38_video[10];
 unsigned video[10];
 for(unsigned i=0;i<10;i++)video[i]=__atomic_load_n(dby38_video+i,__ATOMIC_ACQUIRE);
 snprintf(line,sizeof line,"DBY-U39 VIDEO: open=%u lastMiB=%u c128=%u imports=%u fail=%u rc=%x reqKiB=%u peakKiB=%u allocErr=%u mapErr=%u",
   video[0],video[1],video[2],video[3],video[4],video[5],video[6],video[7],video[8],video[9]);
 dby_usb_line(line);
 snprintf(line,sizeof line,"DBY-U39 OUT: retry=%u partial=%u full=%u busy=%u first=%u clip=%u stream=%u",
    retry38,partial38,full38,busy38,first38,__atomic_load_n(&clip38,__ATOMIC_RELAXED),__atomic_load_n(&stream38,__ATOMIC_RELAXED));
 dby_usb_line(line);
 dby_emit_post_gpu_report(dby_time_s);
 batching38=0;
 __atomic_store_n(&dby_diag_lock,0,__ATOMIC_RELEASE);
}
#endif
void boot_progress_irq(uint64_t pc, uint64_t cpsr, uint64_t sp)
{
  (void)pc;
  (void)cpsr;
  (void)sp;
}
void boot_progress_poll(void) {}
void boot_progress_user_breakpoint(void *state, unsigned esr)
{
  dby_ws_record_trap(state, esr, 0ULL);
}
void boot_progress_user_abort(void *state, unsigned esr, uint64_t fault_addr)
{
  dby_ws_record_trap(state, esr, fault_addr);
}

void boot_progress_critical_exit(int pid, char *name, unsigned long status)
{
  if (__atomic_exchange_n(&dby_diag_lock, 1, __ATOMIC_ACQUIRE)) {
    return;
  }
  char clean[DBY_DIAG_NAME_LEN];
  char line[160];
  dby_sanitize_name(name, clean);
  snprintf(line, sizeof(line), "DBY-U39 CRIT: pid=%d %s st=%lu", pid, clean, status);
  DBY_DIAG_EMIT(line);
  dby_emit_stat_line();
  __atomic_store_n(&dby_diag_lock, 0, __ATOMIC_RELEASE);
}

void boot_progress_process_stage(int pid, const char *name, const char *stage)
{
  if (!name || !stage) {
    return;
  }
  /* load_machfile may still report the old name. Record the later event even when output is busy. */
  if (dby_str_eq(stage, "exec process signature accepted")) {
    dby24_event(name,pid,0);
    if (dby_str_eq(name,"WindowServer")) {
      __atomic_store_n(&dby_ws_pid,pid,__ATOMIC_RELAXED);
      __atomic_fetch_add(&dby_ws_ok,1,__ATOMIC_RELAXED);
    } else if (dby_str_eq(name,"clocksyncd")) __atomic_store_n(&dby_clk_pid,pid,__ATOMIC_RELAXED);
    else if (dby_str_eq(name,"loginwindow")) __atomic_store_n(&dby_lw_pid,pid,__ATOMIC_RELAXED);
    return;
  }
  if (dby_str_eq(stage,"exec process signature REFUSED") && dby_str_eq(name,"WindowServer"))
    __atomic_fetch_add(&dby_ws_rejected,1,__ATOMIC_RELAXED);
  if (!dby_str_eq(stage, "exec load_machfile returned")) {
    return;
  }
  if (__atomic_exchange_n(&dby_diag_lock, 1, __ATOMIC_ACQUIRE)) {
    return;
  }
  char clean[DBY_DIAG_NAME_LEN];
  dby_sanitize_name(name, clean);
  if (dby_str_eq(clean, "WindowServer")) {
    dby_ws_track.exec_cnt++;
  } else if (dby_str_eq(clean, "loginwindow")) {
    dby_lw_track.exec_cnt++;
  } else {
    struct dby_proc_track *et = dby_find_extra_track(clean);
    if (et) et->exec_cnt++;
  }
  for (size_t i = 0; i < sizeof(dby_milestones) / sizeof(dby_milestones[0]); ++i) {
    if (dby_str_eq(clean, dby_milestones[i].name)) {
      if (dby_milestones[i].count < DBY_DIAG_MAX_EXEC_PER_MILESTONE) {
        dby_milestones[i].count++;
        char line[160];
        snprintf(line, sizeof(line), "DBY-U39 EXEC: %s[%d] cnt=%u stage=loaded",
                 clean, pid, dby_milestones[i].count);
        DBY_DIAG_EMIT(line);
        if (dby_str_eq(clean, "WindowServer") && dby_milestones[i].count == 1u) {
          dby_emit_stat_line();
        }
      }
      break;
    }
  }
  __atomic_store_n(&dby_diag_lock, 0, __ATOMIC_RELEASE);
}

void boot_progress_exit(int pid, const char *name, int status, unsigned exit_ns, uint64_t exit_code)
{
  char pre_clean[DBY_DIAG_NAME_LEN];
  dby_sanitize_name(name, pre_clean);
  dby24_event(pre_clean,pid,1);
  if (dby_str_eq(pre_clean,"WindowServer")) {
    __atomic_store_n(&dby_ws_exit_pid,pid,__ATOMIC_RELAXED);
    __atomic_fetch_add(&dby_ws_ends,1,__ATOMIC_RELAXED);
  }
  int sig = status & 0x7f;
  int rc = (status >> 8) & 0xff;

  /* Capture WindowServer crash strictly OUTSIDE dby_diag_lock; retry if previous returned 0. */
  if (dby_str_eq(pre_clean, "WindowServer") && sig >= 3 && sig <= 12 && sig != 9) {
    if (!__atomic_load_n(&dby_ws_crash_locked, __ATOMIC_ACQUIRE) &&
        __atomic_exchange_n(&dby_ws_crash_busy, 1, __ATOMIC_ACQ_REL) == 0) {
      int ok = dby_ws_capture_crash(pid, sig, dby_ws_crash_bt, sizeof(dby_ws_crash_bt),
                                    dby_ws_crash_msg, sizeof(dby_ws_crash_msg));
      if (dby_ws_crash_bt[0] != '\0') {
        __atomic_store_n(&dby_ws_crash_ready, 1, __ATOMIC_RELEASE);
      }
      if (ok) {
        __atomic_store_n(&dby_ws_crash_locked, 1, __ATOMIC_RELEASE);
      }
      __atomic_store_n(&dby_ws_crash_busy, 0, __ATOMIC_RELEASE);
    }
  }

  if (__atomic_exchange_n(&dby_diag_lock, 1, __ATOMIC_ACQUIRE)) {
    return;
  }

  if (dby_str_eq(pre_clean, "WindowServer")) {
    dby_ws_track.exit_cnt++;
    dby_ws_track.last_sig = sig;
    dby_ws_track.last_rc = rc;
    dby_ws_track.last_ns = exit_ns;
    if (dby_ws_track.exit_cnt <= 2u) {
      dby_emit_ws_crash_lines();
    }
  } else if (dby_str_eq(pre_clean, "loginwindow")) {
    dby_lw_track.exit_cnt++;
    dby_lw_track.last_sig = sig;
    dby_lw_track.last_rc = rc;
    dby_lw_track.last_ns = exit_ns;
  } else {
    struct dby_proc_track *et = dby_find_extra_track(pre_clean);
    if (et) {
      et->exit_cnt++;
      et->last_sig = sig;
      et->last_rc = rc;
      et->last_ns = exit_ns;
    }
  }

  int dby_is_key = dby_str_eq(pre_clean, "WindowServer") || dby_str_eq(pre_clean, "loginwindow") ||
                   (dby_find_extra_track(pre_clean) != (struct dby_proc_track *)0);
  if (dby_is_key || !(status == 0 && exit_ns == 0u)) {
    snprintf(dby_recent_exits[dby_recent_exit_idx], sizeof(dby_recent_exits[0]),
             "%s[%d] sig=%d rc=%d ns=%u", pre_clean, pid, sig, rc, exit_ns);
    dby_recent_exit_idx = (dby_recent_exit_idx + 1u) % 10u;
  }

  if (status == 0 && exit_ns == 0u) {
    __atomic_store_n(&dby_diag_lock, 0, __ATOMIC_RELEASE);
    return;
  }

  dby_abnormal_total++;

  struct dby_exit_slot *slot = (struct dby_exit_slot *)0;
  for (unsigned i = 0; i < DBY_DIAG_MAX_NAMES; ++i) {
    if (dby_exit_slots[i].count == 0u) {
      dby_copy_name(dby_exit_slots[i].name, pre_clean);
      slot = &dby_exit_slots[i];
      break;
    }
    if (dby_str_eq(dby_exit_slots[i].name, pre_clean)) {
      slot = &dby_exit_slots[i];
      break;
    }
  }

  unsigned cnt = 1u;
  if (slot) {
    slot->count++;
    slot->last_status = status;
    cnt = slot->count;
  }

  if (dby_exit_lines < DBY_DIAG_MAX_EXIT_LINES && dby_should_log_repeat(cnt)) {
    char line[160];
    snprintf(line, sizeof(line),
             "DBY-U39 EXIT: %s[%d] st=0x%x sig=%d rc=%d ns=%u code=0x%llx cnt=%u",
             pre_clean, pid, (unsigned)status, sig, rc, exit_ns,
             (unsigned long long)exit_code, cnt);
    DBY_DIAG_EMIT(line);
    dby_exit_lines++;
  }

  if ((dby_abnormal_total % DBY_DIAG_STAT_INTERVAL) == 0u && dby_stat_lines < DBY_DIAG_MAX_STAT_LINES) {
    dby_emit_stat_line();
  }
  __atomic_store_n(&dby_diag_lock, 0, __ATOMIC_RELEASE);
}

void boot_progress_panic_hook(void) {}
