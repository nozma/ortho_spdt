// keyboards/split_ortho4x6/keymaps/vial/tb.c

#include "tb.h"
#ifdef LEFT_PIXEL_SCROLL
#    include "left_pixel_scroll.h"
#endif
#include "quantum.h"
#include "pointing_device.h"
#include "split_util.h"
#include "via.h"
#include "vial.h"
#include <string.h>
#include <math.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <limits.h>

// ====== Config (per-side controls) ===============================
#ifndef COCOT_SCROLL_INV_DEFAULT
#    define COCOT_SCROLL_INV_DEFAULT true
#endif

static const uint16_t k_cpi_opts[] = {200, 400, 800, 1600, 3200};
static const uint8_t  k_scr_divs[] = {1, 2, 3, 4, 5, 6}; // shift amount
// 15度刻みで -180..+180 をサポート
static const int16_t  k_angles[]   = {
    -180, -165, -150, -135, -120, -105, -90, -75, -60, -45, -30, -15,
       0,   15,   30,   45,   60,   75,   90,  105,  120,  135,  150,  165,  180
};

#define CPI_OPTION_SIZE (sizeof(k_cpi_opts) / sizeof(k_cpi_opts[0]))
#define SCRL_DIV_SIZE   (sizeof(k_scr_divs) / sizeof(k_scr_divs[0]))
#define ANGLE_SIZE      (sizeof(k_angles)   / sizeof(k_angles[0]))

typedef struct {
    uint8_t cpi_idx;        // 0..CPI_OPTION_SIZE-1
    uint8_t rot_idx;        // 0..ANGLE_SIZE-1
    bool    scroll_mode;    // per-side scroll mode
} tb_side_t;

static tb_side_t gL, gR;
static bool g_reset_transform_state;
static bool      g_scrl_inv           = COCOT_SCROLL_INV_DEFAULT;
static uint8_t   g_scrl_div           = 4; // default divider index
static bool      g_scrl_diag_any      = false;
static bool      g_cursor_accel_enabled = true;

// ====== Scroll curve parameters (global) =========================
// sc_gain 調整用の候補値（7段階、0.5..2.0）
static const float k_sc_gain_table[] = {
    0.50f, 0.75f, 1.00f, 1.25f, 1.50f, 1.75f, 2.00f
};
#define SC_GAIN_SIZE (sizeof(k_sc_gain_table)/sizeof(k_sc_gain_table[0]))

// sc_gamma 調整用の候補値（5段階、0.50..1.50、0.25刻み）
static const float k_sc_gamma_table[] = {
    0.50f, 0.75f, 1.00f, 1.25f, 1.50f
};
#define SC_GAMMA_SIZE (sizeof(k_sc_gamma_table)/sizeof(k_sc_gamma_table[0]))

// 初期インデックスは有効範囲内に設定（tb_loadで上書きされる前提でも安全側に）
static uint8_t g_sc_gain_idx = 3;   // 1.25
static uint8_t g_sc_gamma_idx = 1;  // 0.75

// ====== EEPROM pack/unpack =======================================
static inline uint32_t pack_cfg(void) {
    uint32_t v = 0;
    v |= (uint32_t)(gL.cpi_idx & 0xF)      << 0;  // 4 bits
    v |= (uint32_t)(gL.rot_idx & 0x1F)     << 4;  // 5 bits
    v |= (uint32_t)(gL.scroll_mode ? 1:0)  << 9;  // 1 bit
    v |= (uint32_t)(gR.cpi_idx & 0xF)      << 10; // 4 bits
    v |= (uint32_t)(gR.rot_idx & 0x1F)     << 14; // 5 bits
    v |= (uint32_t)(gR.scroll_mode ? 1:0)  << 19; // 1 bit
    v |= (uint32_t)(g_scrl_inv ? 1:0)      << 20; // 1 bit
    v |= (uint32_t)(g_scrl_div & 0x7)      << 21; // 3 bits
    v |= (uint32_t)(g_sc_gamma_idx & 0x7)  << 24; // 3 bits
    v |= (uint32_t)(g_scrl_diag_any ? 1:0) << 27; // 1 bit
    v |= (uint32_t)(g_sc_gain_idx & 0x7)   << 28; // 3 bits
    if (!g_cursor_accel_enabled) {
        v |= (uint32_t)1 << 31; // 1 bit: cursor acceleration disabled
    }
    return v;
}

static inline void unpack_cfg(uint32_t v) {
    gL.cpi_idx     = (v >> 0)  & 0xF;
    gL.rot_idx     = (v >> 4)  & 0x1F;
    gL.scroll_mode = ((v >> 9)  & 1) != 0;
    gR.cpi_idx     = (v >> 10) & 0xF;
    gR.rot_idx     = (v >> 14) & 0x1F;
    gR.scroll_mode = ((v >> 19) & 1) != 0;
    g_scrl_inv     = ((v >> 20) & 1) != 0;
    g_scrl_div     = (v >> 21) & 0x7;
    g_sc_gamma_idx = (v >> 24) & 0x7;
    g_scrl_diag_any = ((v >> 27) & 1) != 0;
    g_sc_gain_idx  = (v >> 28) & 0x7;
    bool cursor_accel_disabled = ((v >> 31) & 1) != 0;
    g_cursor_accel_enabled = !cursor_accel_disabled;
}

// EEPROMとUSBの両方で同じインデックス範囲を検証する。全ビットを使用する。
static bool tb_config_valid(uint32_t v) {
    return ((v >> 0) & 0xF) < CPI_OPTION_SIZE &&
           ((v >> 4) & 0x1F) < ANGLE_SIZE &&
           ((v >> 10) & 0xF) < CPI_OPTION_SIZE &&
           ((v >> 14) & 0x1F) < ANGLE_SIZE &&
           ((v >> 21) & 0x7) < SCRL_DIV_SIZE &&
           ((v >> 24) & 0x7) < SC_GAMMA_SIZE &&
           ((v >> 28) & 0x7) < SC_GAIN_SIZE;
}

static inline void tb_save(void) { eeconfig_update_kb(pack_cfg()); }

static uint8_t rot_index_for_angle(int16_t deg) {
    for (uint8_t i = 0; i < ANGLE_SIZE; ++i) {
        if (k_angles[i] == deg) return i;
    }
    return 0; // fallback
}

static void tb_defaults(void) {
    gL.cpi_idx = 3; // 1600
    gL.rot_idx = rot_index_for_angle(90);
    gL.scroll_mode = true;

    gR.cpi_idx = 3; // 1600
    gR.rot_idx = rot_index_for_angle(-90);
    gR.scroll_mode = false;

    g_scrl_inv = COCOT_SCROLL_INV_DEFAULT;
    g_scrl_div = 4; // >> 5
    g_sc_gain_idx = 3;  // 1.25
    g_sc_gamma_idx = 1; // 0.75
    g_scrl_diag_any = false;
    g_cursor_accel_enabled = true;
}

// QMKのEEPROM初期化時に明示的に初期値を書く。これにより有効な設定値0も保存できる。
void eeconfig_init_kb(void) {
    tb_defaults();
    tb_save();
    eeconfig_init_user();
}

static void tb_load(void) {
    uint32_t raw = eeconfig_read_kb();
    if (!tb_config_valid(raw)) {
        tb_defaults();
        tb_save();
        return;
    }
    unpack_cfg(raw);
}

// VIAで未処理のコマンドだけがここへ来る。応答の送信はVIA本体が行う。
void raw_hid_receive_kb(uint8_t *data, uint8_t length) {
    if (length != 32 || data[0] != TB_SETTINGS_COMMAND || data[1] != 'T' || data[2] != 'B') {
        if (length) data[0] = id_unhandled;
        return;
    }
    uint8_t version = data[3];
    uint8_t operation = data[4];
    uint32_t config = (uint32_t)data[5] | ((uint32_t)data[6] << 8) |
                      ((uint32_t)data[7] << 16) | ((uint32_t)data[8] << 24);
    bool reserved_nonzero = false;
    for (uint8_t i = 9; i < length; ++i) {
        reserved_nonzero |= data[i] != 0;
    }
    memset(&data[5], 0, length - 5);
    data[6] = is_keyboard_left() ? 1 : 2;

    uint8_t status = TB_SETTINGS_OK;
    if (version != TB_SETTINGS_VERSION) {
        status = TB_SETTINGS_BAD_VERSION;
    } else if (reserved_nonzero || (operation == TB_SETTINGS_GET && config != 0)) {
        status = TB_SETTINGS_BAD_PACKET;
    } else if (operation != TB_SETTINGS_GET && operation != TB_SETTINGS_SET) {
        status = TB_SETTINGS_BAD_OPERATION;
    } else if (operation == TB_SETTINGS_SET) {
        if (!vial_unlocked) {
            status = TB_SETTINGS_LOCKED;
        } else if (!tb_config_valid(config)) {
            status = TB_SETTINGS_INVALID_CONFIG;
        } else if (config != pack_cfg()) {
            unpack_cfg(config);
            tb_save();
            g_reset_transform_state = true;
        }
    }
    data[5] = status;
    if (status == TB_SETTINGS_OK) {
        config = pack_cfg();
        for (uint8_t i = 0; i < 4; ++i) {
            data[7 + i] = (uint8_t)(config >> (8 * i));
        }
    }
}

// ====== Public API ===============================================
void tb_init(void) { tb_load(); }

bool tb_process_record(uint16_t keycode, keyrecord_t* record) {
    // process_record_user() から本関数が呼ばれるため、ここで再帰呼出ししないこと。

    switch (keycode) {
#ifndef MOUSEKEY_ENABLE
        case KC_MS_BTN1 ... KC_MS_BTN8: {
            extern void register_button(bool, enum mouse_buttons);
            register_button(record->event.pressed, MOUSE_BTN_MASK(keycode - KC_MS_BTN1));
            return false;
        }
#endif
        case TB_L_CPI_NEXT:
            if (record->event.pressed) { gL.cpi_idx = (gL.cpi_idx + 1) % CPI_OPTION_SIZE; tb_save(); }
            return false;
        case TB_L_CPI_PREV:
            if (record->event.pressed) { gL.cpi_idx = (gL.cpi_idx + CPI_OPTION_SIZE - 1) % CPI_OPTION_SIZE; tb_save(); }
            return false;
        case TB_L_ROT_R15:
            if (record->event.pressed) { gL.rot_idx = (gL.rot_idx + 1) % ANGLE_SIZE; tb_save(); }
            return false;
        case TB_L_ROT_L15:
            if (record->event.pressed) { gL.rot_idx = (gL.rot_idx + ANGLE_SIZE - 1) % ANGLE_SIZE; tb_save(); }
            return false;
        case TB_R_CPI_NEXT:
            if (record->event.pressed) { gR.cpi_idx = (gR.cpi_idx + 1) % CPI_OPTION_SIZE; tb_save(); }
            return false;
        case TB_R_CPI_PREV:
            if (record->event.pressed) { gR.cpi_idx = (gR.cpi_idx + CPI_OPTION_SIZE - 1) % CPI_OPTION_SIZE; tb_save(); }
            return false;
        case TB_R_ROT_R15:
            if (record->event.pressed) { gR.rot_idx = (gR.rot_idx + 1) % ANGLE_SIZE; tb_save(); }
            return false;
        case TB_R_ROT_L15:
            if (record->event.pressed) { gR.rot_idx = (gR.rot_idx + ANGLE_SIZE - 1) % ANGLE_SIZE; tb_save(); }
            return false;
        case TB_SCR_TOG:
            if (record->event.pressed) {
                gL.scroll_mode = !gL.scroll_mode; // left only
                gR.scroll_mode = false;           // right stays cursor
                tb_save();
            }
            return false;
        case TB_SCR_DIV:
            if (record->event.pressed) {
                g_scrl_div = (g_scrl_div + 1) % SCRL_DIV_SIZE;
                tb_save();
            }
            return false;
        case TB_SCR_AX_TOG:
            if (record->event.pressed) {
                g_scrl_diag_any = !g_scrl_diag_any;
                tb_save();
            }
            return false;
        case TB_SC_GAIN_UP:
            if (record->event.pressed && g_sc_gain_idx + 1 < SC_GAIN_SIZE) {
                g_sc_gain_idx++;
                tb_save();
            }
            return false;
        case TB_SC_GAIN_DN:
            if (record->event.pressed && g_sc_gain_idx > 0) {
                g_sc_gain_idx--;
                tb_save();
            }
            return false;
        case TB_SC_GAMMA_UP:
            if (record->event.pressed) {
                if (g_sc_gamma_idx + 1 < SC_GAMMA_SIZE) { g_sc_gamma_idx++; tb_save(); }
            }
            return false;
        case TB_SC_GAMMA_DN:
            if (record->event.pressed) {
                if (g_sc_gamma_idx > 0) { g_sc_gamma_idx--; tb_save(); }
            }
            return false;
        case TB_SC_RESET:
            if (record->event.pressed) {
                g_sc_gain_idx = 3;   // 1.25
                g_sc_gamma_idx = 1;  // 0.75
                tb_save();
            }
            return false;
        case TB_CUR_ACCEL_TOG:
            if (record->event.pressed) {
                g_cursor_accel_enabled = !g_cursor_accel_enabled;
                tb_save();
            }
            return false;
        default:
            break;
    }

    return true;
}

// ====== Core transform (ported from picot_o44) ===================
static void tb_apply_transform_side(report_mouse_t* mr, bool is_left) {
    static float prev_x_l = 0.0f, prev_y_l = 0.0f;
    static float prev_x_r = 0.0f, prev_y_r = 0.0f;
    static float x_acc_l = 0.0f, y_acc_l = 0.0f;
    static float x_acc_r = 0.0f, y_acc_r = 0.0f;
    static float h_acm_l = 0.0f, v_acm_l = 0.0f;
    static float h_acm_r = 0.0f, v_acm_r = 0.0f;

    if (g_reset_transform_state) {
        prev_x_l = prev_y_l = prev_x_r = prev_y_r = 0.0f;
        x_acc_l = y_acc_l = x_acc_r = y_acc_r = 0.0f;
        h_acm_l = v_acm_l = h_acm_r = v_acm_r = 0.0f;
        g_reset_transform_state = false;
    }

    const float sensitivity = 0.5f;            // base cursor sensitivity
    const float smoothing_factor = 0.7f;       // IIR smoothing
    const float sensitivity_multiplier = 1.5f; // base multiplier

    const tb_side_t* s = is_left ? &gL : &gR;
    double rad = (double)k_angles[s->rot_idx] * (M_PI / 180.0) * -1.0;
    // 回転を適用（Xの余計な反転は行わない）
    float rx = (mr->x * cos(rad) - mr->y * sin(rad));
    float ry = (mr->x * sin(rad) + mr->y * cos(rad));

    float prev_x = is_left ? prev_x_l : prev_x_r;
    float prev_y = is_left ? prev_y_l : prev_y_r;
    float sx = prev_x * smoothing_factor + rx * (1.0f - smoothing_factor);
    float sy = prev_y * smoothing_factor + ry * (1.0f - smoothing_factor);
    if (is_left) { prev_x_l = sx; prev_y_l = sy; } else { prev_x_r = sx; prev_y_r = sy; }

    // 平滑後の値を保存（スクロール専用のカーブに使用）
    float smx = sx, smy = sy;

    bool scroll = is_left ? s->scroll_mode : false;

    float dyn = 1.0f;
    if (!scroll && g_cursor_accel_enabled) {
        float mag = sqrtf(sx * sx + sy * sy);
        float dyn_raw = 1.0f + mag / 10.0f;
        if (dyn_raw < 0.5f) dyn_raw = 0.5f;
        else if (dyn_raw > 3.0f) dyn_raw = 3.0f;
        dyn = dyn_raw;
    }

    // Per-side CPI scaling relative to 800 CPI baseline
    float cpi_scale = (float)k_cpi_opts[s->cpi_idx] / 800.0f;
    sx *= sensitivity_multiplier * dyn * cpi_scale;
    sy *= sensitivity_multiplier * dyn * cpi_scale;

    if (scroll) {
        // スクロール専用の非線形カーブ（低速域を持ち上げ、高速域を圧縮）
        // y = gain * sign(x) * |x|^gamma, 0<gamma
        const float sc_gain  = k_sc_gain_table[g_sc_gain_idx];
        const float sc_gamma = k_sc_gamma_table[g_sc_gamma_idx];

        // 左右のCPI倍率を適用してからスクロール軸とカーブを計算する
        float sx_s = smx * cpi_scale, sy_s = smy * cpi_scale;
#ifdef LEFT_PIXEL_SCROLL
        bool pixel_scroll = left_pixel_scroll_active();
        if (pixel_scroll) {
            // No IIR tail: a stopped sensor contributes exactly zero.
            sx_s = rx * cpi_scale;
            sy_s = ry * cpi_scale;
        }
#endif
        if (!g_scrl_diag_any) {
            if (fabsf(sx_s) > fabsf(sy_s)) {
                sy_s = 0.0f;
            } else {
                sx_s = 0.0f;
            }
        }

        // 非線形変換を適用
        float sx_nl = (sx_s == 0.0f) ? 0.0f : copysignf(sc_gain * powf(fabsf(sx_s), sc_gamma), sx_s);
        float sy_nl = (sy_s == 0.0f) ? 0.0f : copysignf(sc_gain * powf(fabsf(sy_s), sc_gamma), sy_s);

#ifdef LEFT_PIXEL_SCROLL
        if (pixel_scroll) {
            float direction = (g_scrl_inv ? 1.0f : -1.0f) / (1 << k_scr_divs[g_scrl_div]);
            left_pixel_scroll_add(sx_nl * direction, -sy_nl * direction);
            mr->x = mr->y = 0;
            h_acm_l = v_acm_l = prev_x_l = prev_y_l = 0;
            return;
        }
#endif
#ifdef LEFT_PIXEL_SCROLL
        // The ordinary wheel fallback accumulates one tick per four former ticks.
        sx_nl *= 0.25f;
        sy_nl *= 0.25f;
#endif
        float* ph = is_left ? &h_acm_l : &h_acm_r;
        float* pv = is_left ? &v_acm_l : &v_acm_r;
        if (g_scrl_inv) { *ph += sx_nl; *pv -= sy_nl; }
        else            { *ph -= sx_nl; *pv += sy_nl; }

        // シフト量を実数除算で再現（累積は float で保持）
        const int   sh  = k_scr_divs[g_scrl_div];
        const float scl = (float)(1 << sh);

        // 出力の飽和処理（WHEEL_EXTENDED_REPORTに追従）
        float out_h_f = *ph / scl;
        float out_v_f = *pv / scl;

        long out_h = (long)truncf(out_h_f);
        long out_v = (long)truncf(out_v_f);

#ifdef WHEEL_EXTENDED_REPORT
        if (out_h > INT16_MAX) out_h = INT16_MAX; else if (out_h < INT16_MIN) out_h = INT16_MIN;
        if (out_v > INT16_MAX) out_v = INT16_MAX; else if (out_v < INT16_MIN) out_v = INT16_MIN;
#else
        if (out_h > INT8_MAX) out_h = INT8_MAX; else if (out_h < INT8_MIN) out_h = INT8_MIN;
        if (out_v > INT8_MAX) out_v = INT8_MAX; else if (out_v < INT8_MIN) out_v = INT8_MIN;
#endif

        if (out_h) { mr->h += (int)out_h; *ph -= (float)out_h * scl; }
        if (out_v) { mr->v += (int)out_v; *pv -= (float)out_v * scl; }
        mr->x = 0; mr->y = 0;
    } else {
        float* pax = is_left ? &x_acc_l : &x_acc_r;
        float* pay = is_left ? &y_acc_l : &y_acc_r;
        *pax += sx * sensitivity;
        *pay += sy * sensitivity;

        // 出力の飽和処理（MOUSE_EXTENDED_REPORTに追従）
        if (fabsf(*pax) >= 1.0f) {
            long out_x = (long)truncf(*pax);
#ifdef MOUSE_EXTENDED_REPORT
            if (out_x > INT16_MAX) out_x = INT16_MAX; else if (out_x < INT16_MIN) out_x = INT16_MIN;
#else
            if (out_x > INT8_MAX) out_x = INT8_MAX; else if (out_x < INT8_MIN) out_x = INT8_MIN;
#endif
            mr->x = (int)out_x;
            *pax -= (float)out_x;
        } else {
            mr->x = 0;
        }

        if (fabsf(*pay) >= 1.0f) {
            long out_y = (long)truncf(*pay);
#ifdef MOUSE_EXTENDED_REPORT
            if (out_y > INT16_MAX) out_y = INT16_MAX; else if (out_y < INT16_MIN) out_y = INT16_MIN;
#else
            if (out_y > INT8_MAX) out_y = INT8_MAX; else if (out_y < INT8_MIN) out_y = INT8_MIN;
#endif
            mr->y = (int)out_y;
            *pay -= (float)out_y;
        } else {
            mr->y = 0;
        }
    }
}

report_mouse_t tb_task_combined(report_mouse_t left, report_mouse_t right) {
    tb_apply_transform_side(&left, true);
    tb_apply_transform_side(&right, false);
    return pointing_device_combine_reports(left, right);
}
