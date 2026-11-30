#ifndef ADAPTIVE_TRANS_H
#define ADAPTIVE_TRANS_H

typedef enum {
    ADAPTIVE_SRC_OFF = 0,
    ADAPTIVE_SRC_SENSOR = 1,
    ADAPTIVE_SRC_FALLBACK = 2
} AdaptiveTransSource;

typedef struct {
    int enabled;                  /* Non-zero to enable adaptive modulation */
    double temp_start_c;          /* Start adaptive ramp above this temp (default: 50.0 C) */
    double temp_max_c;            /* Full high-demand mode at this temp (default: 80.0 C) */
    double temp_heat_tau_sec;     /* Smoothing time constant when warming (seconds) */
    double temp_cool_tau_sec;     /* Smoothing time constant when cooling (seconds) */
    double sport_rise_tau_sec;    /* Ramp-up smoothing for sport_factor (seconds) */
    double sport_decay_tau_sec;   /* Decay smoothing for sport_factor (seconds) */
    double virt_ambient_c;        /* Fallback virtual thermal baseline (default: 38.0 C) */
    double virt_delta_max_c;      /* Fallback max thermal rise at 100% load (default: 65.0 C) */
    double virt_heat_tau_sec;     /* Fallback virtual heating tau (seconds) */
    double virt_cool_tau_sec;     /* Fallback virtual cooling tau (seconds) */
    double aggression_boost_max;  /* Max fallback burst-aggression contribution [0.0, 1.0] */
} AdaptiveTransConfig;

typedef struct {
    double dt_sec;                /* Time step in seconds */
    double avg_load;              /* Averaged CPU load [0.0, 1.0] */
    double inst_load;             /* Instantaneous CPU load [0.0, 1.0] */
    double delta_spike;           /* Positive spike delta above baseline [0.0, 1.0] */
    double temp_c;                /* Measured CPU temperature in Celsius */
    int has_temp;                 /* Non-zero if temp_c comes from a live hardware sensor */
    double pressure_floor_c;      /* Optional fallback temp floor from OS thermal pressure */
} AdaptiveTransInput;

typedef struct {
    double sport_factor;          /* Normalized adaptive demand [0.0, 1.0] */
    double effective_temp_c;      /* Filtered temperature (sensor or virtual fallback) */
    AdaptiveTransSource source;   /* Active driver source */
    double sustained_load_weight; /* Baseline avg_load weight in raw_throttle */
    double upshift_rpm_boost;     /* Added to relaxed upshift RPM threshold */
    double downshift_rpm_boost;   /* Added to downshift RPM threshold */
    double upshift_max_rpm;       /* High-throttle upshift RPM ceiling */
    double upshift_throttle_exp;  /* Throttle shaping exponent for upshift curve */
    double throttle_release_tau;  /* Throttle release time constant (seconds) */
} AdaptiveTransOutput;

/* Pluggable hook signature invoked per sample by the geared transmission. */
typedef void (*AdaptiveTransHookFn)(
    void *ctx,
    const AdaptiveTransInput *in,
    AdaptiveTransOutput *out
);

typedef struct {
    AdaptiveTransConfig cfg;
    double filtered_temp_c;
    double virtual_temp_c;
    double aggression;
    double sport_factor;
    int has_seen_temp;
} AdaptiveTrans;

/* Returns the default adaptive transmission configuration (50C -> 80C ramp). */
AdaptiveTransConfig adaptive_trans_default_config(void);

/* Initializes an AdaptiveTrans instance (uses defaults if cfg is NULL). */
void adaptive_trans_init(AdaptiveTrans *at, const AdaptiveTransConfig *cfg);

/* Resets dynamic thermal/aggression state while preserving configuration. */
void adaptive_trans_reset(AdaptiveTrans *at);

/* Enables or disables adaptive modulation on this instance. */
void adaptive_trans_set_enabled(AdaptiveTrans *at, int enabled);

/* Fills out with static (Eco) baseline parameters (sport_factor = 0.0). */
void adaptive_trans_static_output(AdaptiveTransOutput *out);

/* Advances the fallback virtual RC thermal model by dt_sec toward
 * virt_ambient_c + virt_delta_max_c * avg_load^1.1 and returns the new temperature (C).
 * Uses adaptive_trans_default_config() when cfg is NULL. */
double adaptive_trans_virtual_temp_step(const AdaptiveTransConfig *cfg, double cur_c, double avg_load, double dt_sec);

/* Evaluates one step of adaptive transmission state (matches AdaptiveTransHookFn). */
void adaptive_trans_evaluate(void *ctx, const AdaptiveTransInput *in, AdaptiveTransOutput *out);

/* Returns a short human-readable label for an AdaptiveTransSource. */
const char *adaptive_trans_source_name(AdaptiveTransSource src);

#endif /* ADAPTIVE_TRANS_H */
