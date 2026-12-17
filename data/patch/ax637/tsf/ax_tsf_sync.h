/* AX TSF SDK: public ABI. Initialize config with ax_tsf_sync_config_default. */

#ifndef AX_TSF_SYNC_H
#define AX_TSF_SYNC_H
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#if defined(_WIN32)
#define AX_TSF_SYNC_API
#else
#define AX_TSF_SYNC_API __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
extern "C" {
#endif
#define AX_TSF_SYNC_VERSION_MAJOR 1
#define AX_TSF_SYNC_VERSION_MINOR 2
struct ax_tsf_sync;
enum ax_tsf_sync_role {
    AX_TSF_SYNC_ROLE_STANDALONE = 0,
    AX_TSF_SYNC_ROLE_CONTROLLER,
    AX_TSF_SYNC_ROLE_FOLLOWER
};
#define AX_TSF_SYNC_MAX_PEERS 8
enum ax_tsf_sync_fault {
    AX_TSF_SYNC_FAULT_NONE = 0,
    AX_TSF_SYNC_FAULT_PULSE_QUEUE
};
struct ax_tsf_sync_frame {
    uint64_t sequence;
    uint64_t target_tsf_us;
    int64_t deadline_mono_ns;
    int64_t edge_mono_ns;
    int64_t late_ns;
    int64_t edge_tsf_ns;
};
typedef int (*ax_tsf_sync_on_frame_fn)(void *user,
                                       const struct ax_tsf_sync_frame *frame);
typedef void (*ax_tsf_sync_on_warning_fn)(void *user, const char *message,
                                          int err);
struct ax_tsf_sync_config {
    const char *mcu_uart;
    unsigned int mcu_baud;
    const char *phc_path;
    int64_t tsf_epoch_ns;
    bool mcu_latch;
    unsigned int mcu_lock_channel;
    uint32_t fps;
    uint32_t width_us;
    const char *pulse_device;
    unsigned int ref_stale_ms;
    uint32_t resample_ms;
    unsigned int cpu;
    int rt_priority;
    bool auto_start;
    unsigned int auto_start_delay_ms;
    enum ax_tsf_sync_role role;
    const char *peers[AX_TSF_SYNC_MAX_PEERS];
    unsigned int peer_count;
    unsigned int listen_port;
    const char *bind_addr;
    uint64_t origin_tsf_us;
    ax_tsf_sync_on_warning_fn on_warning;
    ax_tsf_sync_on_frame_fn on_frame;
    void *user;
    volatile sig_atomic_t *stop_flag;
};
struct ax_tsf_sync_status {
    uint64_t frames;
    uint64_t bad;
    int64_t late_avg_ns;
    int64_t late_max_ns;
    uint64_t gap_events;
    uint64_t skipped;
    int32_t drift_ppb;
    bool trigger_active;
    uint64_t trigger_start_tsf_us;
    bool ref_lost;
    uint64_t ref_lost_events;
    int64_t ref_lost_ms;
    uint64_t free_run_frames;
    bool epoch_lost;
    uint64_t epoch_lost_events;
    int64_t epoch_lost_ms;
    enum ax_tsf_sync_fault fault;
    int fault_errno;
};
enum ax_tsf_sync_log_level {
    AX_TSF_SYNC_LOG_ERROR = 0, 
    AX_TSF_SYNC_LOG_WARN = 1,  
    AX_TSF_SYNC_LOG_INFO = 2,  
    AX_TSF_SYNC_LOG_DEBUG = 3  
};
AX_TSF_SYNC_API void ax_tsf_sync_log_init_from_env(void);
AX_TSF_SYNC_API void ax_tsf_sync_log_set_level(enum ax_tsf_sync_log_level level);
AX_TSF_SYNC_API bool
ax_tsf_sync_log_enabled(enum ax_tsf_sync_log_level level);
AX_TSF_SYNC_API void ax_tsf_sync_log_emit(enum ax_tsf_sync_log_level level,
                                          const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;
#define AX_TSF_SYNC_LOGE(...) ax_tsf_sync_log_emit(AX_TSF_SYNC_LOG_ERROR, __VA_ARGS__)
#define AX_TSF_SYNC_LOGW(...) ax_tsf_sync_log_emit(AX_TSF_SYNC_LOG_WARN, __VA_ARGS__)
#define AX_TSF_SYNC_LOGI(...) ax_tsf_sync_log_emit(AX_TSF_SYNC_LOG_INFO, __VA_ARGS__)
#define AX_TSF_SYNC_LOGD(...) ax_tsf_sync_log_emit(AX_TSF_SYNC_LOG_DEBUG, __VA_ARGS__)
struct ax_tsf_sync_opt {
    unsigned int size;
    const char *aic_dev;
    bool pps_enable;
    int64_t pps_phi_us;
    int64_t pps_period_us;
    bool aic_use_ap_tsf;
    const char *core_dev;
    const char *core_provider_name;
    uint32_t free_run_max_error_ns;
    int32_t free_run_drift_bound_ppb;
};
struct ax_tsf_sync_holdover_status {
    int64_t free_run_error_ns;
    int32_t free_run_drift_bound_ppb;
    bool free_run_error_exceeded;
    uint64_t free_run_error_events;
};
struct ax_tsf_sync_edge_stats {
    unsigned int size;
    uint64_t count;
    int64_t avg_ns;
    int64_t min_ns;
    int64_t max_ns;
};
AX_TSF_SYNC_API void
ax_tsf_sync_config_default(struct ax_tsf_sync_config *config);
AX_TSF_SYNC_API int ax_tsf_sync_open(struct ax_tsf_sync **out,
                                     const struct ax_tsf_sync_config *config);
AX_TSF_SYNC_API int ax_tsf_sync_open_ex(struct ax_tsf_sync **out,
                                        const struct ax_tsf_sync_config *config,
                                        const struct ax_tsf_sync_opt *opt);
AX_TSF_SYNC_API int ax_tsf_sync_start(struct ax_tsf_sync *sync);
AX_TSF_SYNC_API int ax_tsf_sync_run(struct ax_tsf_sync *sync);
AX_TSF_SYNC_API void ax_tsf_sync_status(const struct ax_tsf_sync *sync,
                                        struct ax_tsf_sync_status *status);
AX_TSF_SYNC_API void ax_tsf_sync_holdover_status(
    const struct ax_tsf_sync *sync, struct ax_tsf_sync_holdover_status *status,
    size_t size);
AX_TSF_SYNC_API void ax_tsf_sync_edge_stats(const struct ax_tsf_sync *sync,
                                            struct ax_tsf_sync_edge_stats *stats);
AX_TSF_SYNC_API int ax_tsf_sync_tsf_from_stimer(const struct ax_tsf_sync *sync,
                                                uint64_t stimer_ns,
                                                uint64_t *tsf_us);
AX_TSF_SYNC_API void ax_tsf_sync_close(struct ax_tsf_sync *sync);
#ifdef __cplusplus
}
#endif
#endif 
