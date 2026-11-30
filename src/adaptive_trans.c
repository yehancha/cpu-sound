#include "adaptive_trans.h"

#include <math.h>
#include <stddef.h>

static double clamp_d(double v, double lo, double hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static double ema_step(double cur, double target, double dt, double tau) {
    if (dt <= 0.0) return cur;
    if (tau <= 1e-6) return target;
    double alpha = 1.0 - exp(-dt / tau);
    return cur + alpha * (target - cur);
}

AdaptiveTransConfig adaptive_trans_default_config(void) {
    AdaptiveTransConfig cfg;
    cfg.enabled = 1;
    cfg.temp_start_c = 50.0;
    cfg.temp_max_c = 80.0;
    cfg.temp_heat_tau_sec = 0.25;
    cfg.temp_cool_tau_sec = 0.50;
    cfg.sport_rise_tau_sec = 0.35;
    cfg.sport_decay_tau_sec = 1.0;
    cfg.virt_ambient_c = 38.0;
    cfg.virt_delta_max_c = 65.0;
    cfg.virt_heat_tau_sec = 22.0;
    cfg.virt_cool_tau_sec = 35.0;
    cfg.aggression_boost_max = 0.35;
    return cfg;
}

void adaptive_trans_init(AdaptiveTrans *at, const AdaptiveTransConfig *cfg) {
    if (!at) return;
    at->cfg = cfg ? *cfg : adaptive_trans_default_config();
    adaptive_trans_reset(at);
}

void adaptive_trans_reset(AdaptiveTrans *at) {
    if (!at) return;
    at->filtered_temp_c = at->cfg.virt_ambient_c;
    at->virtual_temp_c = at->cfg.virt_ambient_c;
    at->aggression = 0.0;
    at->sport_factor = 0.0;
    at->has_seen_temp = 0;
}

void adaptive_trans_set_enabled(AdaptiveTrans *at, int enabled) {
    if (!at) return;
    at->cfg.enabled = enabled ? 1 : 0;
    if (!at->cfg.enabled) {
        at->sport_factor = 0.0;
    }
}

void adaptive_trans_static_output(AdaptiveTransOutput *out) {
    if (!out) return;
    out->sport_factor = 0.0;
    out->effective_temp_c = 38.0;
    out->source = ADAPTIVE_SRC_OFF;
    out->sustained_load_weight = 0.06;
    out->upshift_rpm_boost = 0.0;
    out->downshift_rpm_boost = 0.0;
    out->upshift_max_rpm = 6400.0;
    out->upshift_throttle_exp = 0.607;
    out->throttle_release_tau = 2.20;
}

double adaptive_trans_virtual_temp_step(const AdaptiveTransConfig *cfg, double cur_c, double avg_load, double dt_sec) {
    AdaptiveTransConfig defaults;
    if (!cfg) {
        defaults = adaptive_trans_default_config();
        cfg = &defaults;
    }
    double load = clamp_d(avg_load, 0.0, 1.0);
    double target = cfg->virt_ambient_c + cfg->virt_delta_max_c * pow(load, 1.10);
    double tau = (target > cur_c) ? cfg->virt_heat_tau_sec : cfg->virt_cool_tau_sec;
    return ema_step(cur_c, target, (dt_sec > 0.0) ? dt_sec : 0.0, tau);
}

void adaptive_trans_evaluate(void *ctx, const AdaptiveTransInput *in, AdaptiveTransOutput *out) {
    adaptive_trans_static_output(out);
    if (!ctx || !in || !out) return;

    AdaptiveTrans *at = (AdaptiveTrans *)ctx;
    if (!at->cfg.enabled) {
        out->effective_temp_c = at->filtered_temp_c;
        return;
    }

    double dt = (in->dt_sec > 0.0) ? in->dt_sec : 0.0;
    double avg_load = clamp_d(in->avg_load, 0.0, 1.0);
    double delta_spike = clamp_d(in->delta_spike, 0.0, 1.0);

    /* Update fallback virtual RC thermal model from CPU load */
    at->virtual_temp_c = adaptive_trans_virtual_temp_step(&at->cfg, at->virtual_temp_c, avg_load, dt);

    /* Update burst/kickdown aggression memory (used when hardware temp is absent) */
    double agg_target = (delta_spike > 0.05) ? clamp_d(delta_spike * 2.0, 0.0, 1.0) : 0.0;
    double agg_tau = (agg_target > at->aggression) ? 0.60 : 18.0;
    at->aggression = ema_step(at->aggression, agg_target, dt, agg_tau);

    /* Select primary hardware temp or fallback virtual + OS pressure floor */
    double raw_temp_c = 0.0;
    if (in->has_temp) {
        raw_temp_c = in->temp_c;
        if (!at->has_seen_temp) {
            at->filtered_temp_c = raw_temp_c;
            at->has_seen_temp = 1;
        }
    } else {
        at->has_seen_temp = 0;
        raw_temp_c = fmax(at->virtual_temp_c, in->pressure_floor_c);
    }

    double temp_tau = (raw_temp_c > at->filtered_temp_c)
        ? at->cfg.temp_heat_tau_sec
        : at->cfg.temp_cool_tau_sec;
    at->filtered_temp_c = ema_step(at->filtered_temp_c, raw_temp_c, dt, temp_tau);

    /* Map filtered temp above start_c (50C -> 80C+) to normalized [0.0, 1.0] */
    double span = at->cfg.temp_max_c - at->cfg.temp_start_c;
    if (span < 1.0) span = 1.0;
    double temp_sport = clamp_d((at->filtered_temp_c - at->cfg.temp_start_c) / span, 0.0, 1.0);

    double target_sport = temp_sport;
    if (!in->has_temp && at->cfg.aggression_boost_max > 0.0) {
        double agg_contrib = clamp_d(
            fmax(0.0, at->aggression - 0.15) * at->cfg.aggression_boost_max,
            0.0,
            at->cfg.aggression_boost_max
        );
        target_sport = fmax(temp_sport, agg_contrib);
    }

    double sport_tau = (target_sport > at->sport_factor)
        ? at->cfg.sport_rise_tau_sec
        : at->cfg.sport_decay_tau_sec;
    at->sport_factor = ema_step(at->sport_factor, target_sport, dt, sport_tau);
    if (target_sport <= 0.0 && at->sport_factor < 1e-4) {
        at->sport_factor = 0.0;
    }

    double s = clamp_d(at->sport_factor, 0.0, 1.0);
    out->sport_factor = s;
    out->effective_temp_c = at->filtered_temp_c;
    out->source = (s <= 0.0)
        ? ADAPTIVE_SRC_OFF
        : (in->has_temp ? ADAPTIVE_SRC_SENSOR : ADAPTIVE_SRC_FALLBACK);

    /* Morph transmission schedule while keeping G5 reachable at 80C+ & 100% CPU */
    out->sustained_load_weight = 0.06 + 0.64 * s;
    out->upshift_rpm_boost = 2300.0 * s;
    out->downshift_rpm_boost = 1350.0 * s;
    out->upshift_max_rpm = 6400.0 + 200.0 * s;
    out->upshift_throttle_exp = 0.607 + (1.0 - 0.607) * s;
    out->throttle_release_tau = 2.20 + 1.80 * s;
}

const char *adaptive_trans_source_name(AdaptiveTransSource src) {
    switch (src) {
        case ADAPTIVE_SRC_SENSOR:   return "Temp";
        case ADAPTIVE_SRC_FALLBACK: return "Fallback";
        case ADAPTIVE_SRC_OFF:
        default:                    return "Eco";
    }
}
