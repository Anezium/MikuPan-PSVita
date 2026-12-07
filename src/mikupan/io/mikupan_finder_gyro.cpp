#include "mikupan/mikupan_region.h"
#include "mikupan_finder_gyro.h"

#include "mikupan/debug/mikupan_logging_c.h"
#include "mikupan/mikupan_config.h"
#include "mikupan/ui/mikupan_rml_options.h"
#include "mikupan/ui/mikupan_ui.h"

#include <SDL3/SDL_stdinc.h>

#include <cstring>

#ifdef __vita__
#include <psp2/motion.h>

#include <cstdint>
#endif

MIKUPAN_NAMESPACE_BEGIN

namespace
{
constexpr float DegToRad(float degrees)
{
    return degrees * (SDL_PI_F / 180.0f);
}

constexpr float kRadToDeg = 180.0f / SDL_PI_F;

/* Rotation slower than this is eased toward zero (out = rate * rate / this):
 * the fraction of a degree a second a gyro reads after calibration cannot
 * creep the view, and a deliberate turn passes untouched. */
constexpr float kTightenRad = DegToRad(2.0f);

/* "Still", for calibration: every axis within the noise of its own short
 * average, and that average under the cap -- no gyro's bias is anywhere near
 * ten degrees a second, so anything faster is the pad moving, however
 * smoothly.  There is deliberately no test against the current bias estimate:
 * a wrong estimate would then refuse the very samples that correct it. */
constexpr float kStillNoiseRad = DegToRad(2.0f);
constexpr float kStillCapRad = DegToRad(10.0f);
constexpr float kFastTauS = 0.2f;    /* the short average */
constexpr float kSettleS = 0.5f;     /* still this long before learning */
constexpr float kFirstTauS = 0.25f;  /* learning rate until calibrated... */
constexpr float kBiasTauS = 1.0f;    /* ...and after */
constexpr float kCalibratedS = 1.0f; /* learning this long counts as done */

/* A gap longer than this between two samples is a pad waking up or the window
 * coming back, not a turn; the sample is weighted at the nominal rate
 * instead. */
constexpr float kMaxDtS = 0.05f;
constexpr float kFallbackHz = 250.0f;

/* The open pad: whether it has a gyro, whether it is reporting, its rate. */
SDL_Gamepad* s_gamepad = nullptr;
bool s_has_gyro = false;
bool s_active = false;
float s_rate_hz = 0.0f;
bool s_enable_failure_logged = false;

/* The game's requests, for the frame now running and the one before.  Both
 * count, so aiming neither drops in the gap between a frame starting and the
 * game asking again, nor outlives the finder by more than a frame. */
bool s_request = false;
bool s_request_prev = false;
/* A menu is over the game and owns the pad. */
bool s_suppressed = false;

/* Sensor timestamp of the last sample, 0 for none since the pad (re)started. */
Uint64 s_last_ns = 0;

/* Calibration, all in radians a second, SDL's axes (pitch, yaw, roll). */
float s_fast[3] = {};
bool s_fast_valid = false;
float s_bias[3] = {};
float s_still_s = 0.0f;
float s_calibrated_s = 0.0f;

/* The last sample, bias removed, in the camera's signs -- for the readout. */
float s_rate_yaw = 0.0f;
float s_rate_pitch = 0.0f;

/* Turn gathered since the last frame, and the last frame's share of it, in
 * radians in the camera's signs (yaw right, pitch up), before sensitivity. */
float s_motion_yaw = 0.0f;
float s_motion_pitch = 0.0f;
float s_look_yaw = 0.0f;
float s_look_pitch = 0.0f;

#ifdef __vita__
/* The console's own motion sensor, read straight from SceMotion each frame
 * rather than through SDL's gamepad sensors (the PS Vita pad reports none).
 * SDL_INIT_SENSOR already starts and stops the sampling. */
constexpr int kVitaRecords = 64;
/* Frames with no new record before the counter is taken to have restarted,
 * as it does across suspend and resume. */
constexpr int kVitaStaleFrames = 30;
constexpr int kVitaMaxErrorStreak = 10;

bool s_vita_synced = false;
bool s_vita_motion_unavailable = false; /* PS TV, or repeated read errors */
bool s_vita_has_last = false;
uint32_t s_vita_last_counter = 0;
uint32_t s_vita_last_ts = 0; /* microseconds, wraps every 71.6 minutes */
Uint64 s_vita_accum_ns = 0;  /* the sample clock handed to Sample(), never 0 */
int s_vita_stale_frames = 0;
int s_vita_error_streak = 0;
bool s_vita_diag_logged = false;
SceMotionSensorState s_vita_states[kVitaRecords];

void VitaResetPoll(void)
{
    s_vita_has_last = false;
    s_vita_stale_frames = 0;
}
#endif

MikuPan_ConfigFinderGyro& Settings(void)
{
    return mikupan_configuration.input.finder_gyro;
}

bool Aiming(void)
{
    return s_request || s_request_prev;
}

/* Drop motion in flight and the sample clock, keeping the calibration.  For
 * anything that breaks the run of samples: focus lost, the gyro switched. */
void ClearMotion(void)
{
    s_last_ns = 0;
    s_motion_yaw = 0.0f;
    s_motion_pitch = 0.0f;
    s_look_yaw = 0.0f;
    s_look_pitch = 0.0f;
    s_rate_yaw = 0.0f;
    s_rate_pitch = 0.0f;
    s_still_s = 0.0f;
    s_fast_valid = false;
}

/* Forget the bias as well.  A different pad has a different one. */
void ResetCalibration(void)
{
    ClearMotion();
    std::memset(s_bias, 0, sizeof(s_bias));
    s_calibrated_s = 0.0f;
}

const char* PadName(void)
{
    const char* name = SDL_GetGamepadName(s_gamepad);
    return name != nullptr && name[0] != '\0' ? name : "<unknown controller>";
}

/* Bring the open pad's gyro in line with the setting: on when there is a pad,
 * it has a gyro and gyro aiming is on, off otherwise.  Called when a pad opens
 * and when the setting changes; harmless to call again. */
void SyncSensor(void)
{
#ifdef __vita__
    /* The sensor belongs to the console, not to whichever pad SDL opened. */
    s_vita_synced = true;
    s_has_gyro = !s_vita_motion_unavailable;
    const bool vita_want = s_has_gyro && Settings().enabled != 0;
    if (vita_want != s_active)
    {
        ClearMotion();
        VitaResetPoll();
    }
    s_active = vita_want;
#else

    if (s_gamepad == nullptr)
    {
        s_has_gyro = false;
        s_active = false;
        s_rate_hz = 0.0f;
        ClearMotion();
        return;
    }

    s_has_gyro = SDL_GamepadHasSensor(s_gamepad, SDL_SENSOR_GYRO);
    bool want = s_has_gyro && Settings().enabled != 0;

    if (s_has_gyro && !SDL_SetGamepadSensorEnabled(s_gamepad, SDL_SENSOR_GYRO, want))
    {
        if (!s_enable_failure_logged)
        {
            s_enable_failure_logged = true;
            info_log("Could not %s the gyro on %s: %s", want ? "enable" : "disable",
                     PadName(), SDL_GetError());
        }
        want = false;
    }

    if (want != s_active)
    {
        ClearMotion();
    }
    s_active = want;
    s_rate_hz = s_has_gyro ? SDL_GetGamepadSensorDataRate(s_gamepad, SDL_SENSOR_GYRO)
                           : 0.0f;
#endif
}

/* One gyro sample: learn the bias when the pad is still and nobody is aiming,
 * and while the game is aiming add the turn to this frame's motion. */
void Sample(const float* w, Uint64 sample_ns)
{
    if (!s_active)
    {
        return;
    }

    float dt = 0.0f;
    if (s_last_ns != 0 && sample_ns > s_last_ns)
    {
        dt = static_cast<float>(static_cast<double>(sample_ns - s_last_ns) * 1.0e-9);
    }
    s_last_ns = sample_ns;
    if (!(dt > 0.0f) || dt > kMaxDtS)
    {
        dt = 1.0f / (s_rate_hz > 0.0f ? s_rate_hz : kFallbackHz);
    }

    /* Calibration. */
    if (!s_fast_valid)
    {
        std::memcpy(s_fast, w, sizeof(s_fast));
        s_fast_valid = true;
    }
    else
    {
        const float k = dt / (kFastTauS + dt);
        for (int i = 0; i < 3; i++)
        {
            s_fast[i] += (w[i] - s_fast[i]) * k;
        }
    }

    bool still = true;
    for (int i = 0; i < 3; i++)
    {
        if (SDL_fabsf(w[i] - s_fast[i]) > kStillNoiseRad
            || SDL_fabsf(s_fast[i]) > kStillCapRad)
        {
            still = false;
        }
    }

    /* Never while aiming: a slow, steady turn through the finder is exactly
     * what a still pad with a bias looks like. */
    if (still && !Aiming())
    {
        s_still_s += dt;
        if (s_still_s >= kSettleS)
        {
            const float tau = s_calibrated_s < kCalibratedS ? kFirstTauS : kBiasTauS;
            const float k = dt / (tau + dt);
            for (int i = 0; i < 3; i++)
            {
                s_bias[i] += (s_fast[i] - s_bias[i]) * k;
            }
            if (s_calibrated_s < kCalibratedS)
            {
                s_calibrated_s += dt;
            }
        }
    }
    else
    {
        s_still_s = 0.0f;
    }

    float r[3];
    for (int i = 0; i < 3; i++)
    {
        r[i] = w[i] - s_bias[i];
    }

    /* SDL's rotations are counter-clockwise positive seen from the axis's own
     * end: positive yaw points the pad left, positive roll leans its top left,
     * positive pitch lifts its far edge.  The camera turns right on positive
     * yaw and looks up on positive pitch, so the turn axis is negated. */
    const float turn =
        Settings().turn_axis == MIKUPAN_FINDER_GYRO_TURN_ROLL ? r[2] : r[1];
    float yaw = -turn;
    float pitch = r[0];
    s_rate_yaw = yaw;
    s_rate_pitch = pitch;

    const float speed = SDL_sqrtf(yaw * yaw + pitch * pitch);
    if (speed < kTightenRad)
    {
        const float k = speed / kTightenRad;
        yaw *= k;
        pitch *= k;
    }

    if (Aiming() && !s_suppressed)
    {
        s_motion_yaw += yaw * dt;
        s_motion_pitch += pitch * dt;
    }
}

#ifdef __vita__
/* Hand every SceMotion record that arrived since the last frame to Sample(),
 * oldest first, on the sensor's own microsecond clock. */
void VitaPollMotion(void)
{
    if (!s_vita_synced)
    {
        SyncSensor();
    }
    if (!s_active)
    {
        return;
    }

    SceMotionSensorState* states = s_vita_states;
    const int rc = sceMotionGetSensorState(states, kVitaRecords);
    if (rc < 0)
    {
        if (rc == static_cast<int>(SCE_MOTION_ERROR_NOT_SAMPLING))
        {
            sceMotionStartSampling();
        }
        ClearMotion();
        VitaResetPoll();
        if (++s_vita_error_streak >= kVitaMaxErrorStreak)
        {
            s_vita_motion_unavailable = true;
            s_has_gyro = false;
            s_active = false;
            info_log("SceMotion read failed %d times (last 0x%08X); gyro aiming disabled",
                     s_vita_error_streak, static_cast<unsigned int>(rc));
        }
        return;
    }
    s_vita_error_streak = 0;

    if (!s_vita_has_last)
    {
        /* Start from the newest record alone, so no stale gap reads as a
         * turn. */
        int newest = 0;
        for (int i = 1; i < kVitaRecords; i++)
        {
            if (static_cast<int32_t>(states[i].counter - states[newest].counter) > 0)
            {
                newest = i;
            }
        }
        const SceMotionSensorState& rec = states[newest];
        s_vita_last_counter = rec.counter;
        s_vita_last_ts = rec.timestamp;
        s_vita_accum_ns = 1000000ULL;
        s_vita_has_last = true;
        s_vita_stale_frames = 0;
        const float w[3] = {rec.gyro.x, rec.gyro.y, rec.gyro.z};
        Sample(w, s_vita_accum_ns);
        return;
    }

    /* The records newer than the last one handled, sorted oldest first. */
    int order[kVitaRecords];
    int count = 0;
    for (int i = 0; i < kVitaRecords; i++)
    {
        const int32_t ahead =
            static_cast<int32_t>(states[i].counter - s_vita_last_counter);
        if (ahead <= 0)
        {
            continue;
        }
        int j = count++;
        while (j > 0
               && static_cast<int32_t>(states[order[j - 1]].counter - s_vita_last_counter)
                      > ahead)
        {
            order[j] = order[j - 1];
            j--;
        }
        order[j] = i;
    }

    if (count == 0)
    {
        if (++s_vita_stale_frames >= kVitaStaleFrames)
        {
            ClearMotion();
            VitaResetPoll();
        }
        return;
    }

    uint32_t first_dt_us = 0;
    for (int n = 0; n < count; n++)
    {
        const SceMotionSensorState& rec = states[order[n]];
        s_vita_stale_frames = 0;
        const uint32_t dt_us = rec.timestamp - s_vita_last_ts;
        s_vita_last_ts = rec.timestamp;
        s_vita_last_counter = rec.counter;
        if (n == 0)
        {
            first_dt_us = dt_us;
        }

        s_vita_accum_ns += static_cast<Uint64>(dt_us) * 1000ULL;
        if (s_vita_accum_ns == 0)
        {
            s_vita_accum_ns = 1;
        }

        if (dt_us > 500 && dt_us < 50000)
        {
            const float hz = 1.0e6f / static_cast<float>(dt_us);
            s_rate_hz = s_rate_hz > 0.0f ? s_rate_hz * 0.9f + hz * 0.1f : hz;
        }

        const float w[3] = {rec.gyro.x, rec.gyro.y, rec.gyro.z};
        Sample(w, s_vita_accum_ns);
    }

    if (!s_vita_diag_logged && count >= 2)
    {
        s_vita_diag_logged = true;
        const SceMotionSensorState& last = states[order[count - 1]];
        info_log("SceMotion: %d records, dt %u us, %.1f Hz, gyro=(%.4f, %.4f, %.4f)",
                 count, static_cast<unsigned int>(first_dt_us),
                 static_cast<double>(s_rate_hz), static_cast<double>(last.gyro.x),
                 static_cast<double>(last.gyro.y), static_cast<double>(last.gyro.z));
    }
}
#endif
}// namespace

MIKUPAN_EXTERN_C {

void MikuPan_FinderGyroSetGamepad(SDL_Gamepad* gamepad)
{
    /* ImGui holds every pad open, so the one being left would go on reporting
     * after the game has closed it. */
#ifndef __vita__
    if (s_gamepad != nullptr && s_active)
    {
        SDL_SetGamepadSensorEnabled(s_gamepad, SDL_SENSOR_GYRO, false);
    }
#endif
    s_gamepad = gamepad;

    if (gamepad != nullptr)
    {
        ResetCalibration();
    }
    SyncSensor();
    if (gamepad == nullptr)
    {
        return;
    }

#ifdef __vita__
    info_log("PS Vita motion sensor %s; gyro aiming is %s",
             s_has_gyro ? "found" : "unavailable", s_active ? "on" : "off");
    return;
#endif

    if (s_has_gyro)
    {
        info_log("%s has a gyro (%.0f Hz); gyro aiming is %s", PadName(),
                 static_cast<double>(s_rate_hz), s_active ? "on" : "off");
    }
    else
    {
        info_log("%s reports no gyro", PadName());
    }
}

void MikuPan_FinderGyroProcessEvent(const SDL_Event* event)
{
    if (event == nullptr)
    {
        return;
    }

    if (event->type == SDL_EVENT_GAMEPAD_SENSOR_UPDATE)
    {
#ifdef __vita__
        /* Read from SceMotion in MikuPan_FinderGyroBeginFrame() instead. */
        return;
#endif
        if (event->gsensor.sensor == SDL_SENSOR_GYRO && s_gamepad != nullptr
            && event->gsensor.which == SDL_GetGamepadID(s_gamepad))
        {
            /* The pad's own clock when it has one; SDL's arrival time is
             * jittered by USB and by how events were batched. */
            Sample(event->gsensor.data, event->gsensor.sensor_timestamp != 0
                                            ? event->gsensor.sensor_timestamp
                                            : event->gsensor.timestamp);
        }
    }
    else if (event->type == SDL_EVENT_WINDOW_FOCUS_LOST)
    {
        /* SDL stops delivering pad events to a window in the background, so
         * the next sample after it comes back is no continuation of this
         * one. */
        ClearMotion();
#ifdef __vita__
        VitaResetPoll();
#endif
    }
}

void MikuPan_FinderGyroBeginFrame(void)
{
#ifdef __vita__
    /* Before the request rotates, so these samples count toward the frame
     * that asked for them. */
    VitaPollMotion();
#endif

    s_request_prev = s_request;
    s_request = false;
    s_suppressed = MikuPan_UiIsMenuOpen() || MikuPan_RmlOptionsIsOpen();

    s_look_yaw = s_request_prev ? s_motion_yaw : 0.0f;
    s_look_pitch = s_request_prev ? s_motion_pitch : 0.0f;
    s_motion_yaw = 0.0f;
    s_motion_pitch = 0.0f;
}

void MikuPan_FinderGyroRequest(void)
{
    s_request = true;
}

int MikuPan_FinderGyroLook(float* yaw, float* pitch)
{
    float x = 0.0f;
    float y = 0.0f;

    if (s_active && !s_suppressed)
    {
        const MikuPan_ConfigFinderGyro& settings = Settings();
        x = s_look_yaw * settings.sensitivity;
        y = s_look_pitch * settings.sensitivity;

        if (settings.invert_x != 0)
        {
            x = -x;
        }
        if (settings.invert_y != 0)
        {
            y = -y;
        }
    }

    if (yaw != nullptr)
    {
        *yaw = x;
    }
    if (pitch != nullptr)
    {
        *pitch = y;
    }
    return x != 0.0f || y != 0.0f;
}

int MikuPan_FinderGyroEnabled(void)
{
    return Settings().enabled;
}

void MikuPan_SetFinderGyroEnabled(int enabled)
{
    enabled = enabled ? 1 : 0;
    if (enabled == Settings().enabled)
    {
        return;
    }
    Settings().enabled = enabled;

    /* Switch the pad's sensor with it, so a pad whose gyro is not wanted is
     * not streaming hundreds of reports a second for nothing. */
    SyncSensor();
}

float MikuPan_FinderGyroSensitivity(void)
{
    return Settings().sensitivity;
}

void MikuPan_SetFinderGyroSensitivity(float sensitivity)
{
    /* Written so a NaN lands on the floor too. */
    if (!(sensitivity >= MIKUPAN_FINDER_GYRO_SENSITIVITY_MIN))
    {
        sensitivity = MIKUPAN_FINDER_GYRO_SENSITIVITY_MIN;
    }
    else if (sensitivity > MIKUPAN_FINDER_GYRO_SENSITIVITY_MAX)
    {
        sensitivity = MIKUPAN_FINDER_GYRO_SENSITIVITY_MAX;
    }
    Settings().sensitivity = sensitivity;
}

int MikuPan_FinderGyroInvertX(void)
{
    return Settings().invert_x;
}

void MikuPan_SetFinderGyroInvertX(int invert)
{
    Settings().invert_x = invert ? 1 : 0;
}

int MikuPan_FinderGyroInvertY(void)
{
    return Settings().invert_y;
}

void MikuPan_SetFinderGyroInvertY(int invert)
{
    Settings().invert_y = invert ? 1 : 0;
}

int MikuPan_FinderGyroTurnAxis(void)
{
    return Settings().turn_axis;
}

void MikuPan_SetFinderGyroTurnAxis(int axis)
{
    Settings().turn_axis = axis == MIKUPAN_FINDER_GYRO_TURN_ROLL
                               ? MIKUPAN_FINDER_GYRO_TURN_ROLL
                               : MIKUPAN_FINDER_GYRO_TURN_YAW;
}

int MikuPan_FinderGyroSettingsAreDefault(void)
{
    const MikuPan_ConfigFinderGyro& settings = Settings();
    return settings.enabled == MIKUPAN_FINDER_GYRO_ENABLED_DEFAULT
           && settings.sensitivity == MIKUPAN_FINDER_GYRO_SENSITIVITY_DEFAULT
           && settings.invert_x == 0 && settings.invert_y == 0
           && settings.turn_axis == MIKUPAN_FINDER_GYRO_TURN_YAW;
}

void MikuPan_FinderGyroResetSettings(void)
{
    MikuPan_SetFinderGyroSensitivity(MIKUPAN_FINDER_GYRO_SENSITIVITY_DEFAULT);
    MikuPan_SetFinderGyroInvertX(0);
    MikuPan_SetFinderGyroInvertY(0);
    MikuPan_SetFinderGyroTurnAxis(MIKUPAN_FINDER_GYRO_TURN_YAW);
    MikuPan_SetFinderGyroEnabled(MIKUPAN_FINDER_GYRO_ENABLED_DEFAULT);
}

void MikuPan_FinderGyroRecalibrate(void)
{
    ResetCalibration();
    info_log("Gyro calibration restarted");
}

void MikuPan_FinderGyroGetStatus(MikuPan_FinderGyroStatus* out)
{
    if (out == nullptr)
    {
        return;
    }

#ifdef __vita__
    if (!s_vita_synced)
    {
        SyncSensor();
    }
    /* The console is the pad. */
    out->has_gamepad = 1;
#else
    out->has_gamepad = s_gamepad != nullptr;
#endif
    out->has_gyro = s_has_gyro;
    out->active = s_active;
    out->aiming = Aiming();
    out->rate_hz = s_rate_hz;
    out->calibration =
        s_calibrated_s >= kCalibratedS ? 1.0f : s_calibrated_s / kCalibratedS;
    for (int i = 0; i < 3; i++)
    {
        out->bias_deg[i] = s_bias[i] * kRadToDeg;
    }
    out->rate_yaw_deg = s_rate_yaw * kRadToDeg;
    out->rate_pitch_deg = s_rate_pitch * kRadToDeg;
}

}

MIKUPAN_NAMESPACE_END
