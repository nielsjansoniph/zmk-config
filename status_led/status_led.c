/*
 * Status LED for split peripherals (e.g. Corne halves with a dongle).
 *
 * Uses the single on-board LED (node label `blue_led`, or alias `status-led`)
 * to show:
 *   - fast blink          : not bonded to a central -> pairing
 *   - slow blink          : bonded, but connection to the central lost
 *   - one long flash      : (re)connected to the central
 *   - double flash, every
 *     few seconds         : battery below CONFIG_ZMK_STATUS_LED_LOW_BATTERY_PERCENT
 *
 * To save battery, patterns are only shown while the half is ACTIVE (a key
 * was pressed within CONFIG_ZMK_IDLE_TIMEOUT). Press any key to see the
 * current state again. The LED is switched off synchronously before ZMK puts
 * the half into deep sleep, because nRF GPIOs keep their level in System OFF.
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/init.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/logging/log.h>

#include <zmk/activity.h>
#include <zmk/battery.h>
#include <zmk/event_manager.h>
#include <zmk/events/activity_state_changed.h>
#include <zmk/events/battery_state_changed.h>
#include <zmk/events/split_peripheral_status_changed.h>
#include <zmk/split/bluetooth/peripheral.h>

LOG_MODULE_REGISTER(status_led, CONFIG_ZMK_LOG_LEVEL);

#if DT_NODE_EXISTS(DT_ALIAS(status_led))
#define LED_NODE DT_ALIAS(status_led)
#else
#define LED_NODE DT_NODELABEL(blue_led)
#endif

static const struct gpio_dt_spec led = GPIO_DT_SPEC_GET(LED_NODE, gpios);

/* Patterns: durations in ms, alternating on/off, starting with "on". */
static const uint16_t pattern_pairing[] = {100, 100};
static const uint16_t pattern_lost[] = {200, 1300};
static const uint16_t pattern_low_battery[] = {80, 150, 80,
                                               CONFIG_ZMK_STATUS_LED_LOW_BATTERY_INTERVAL_MS};
static const uint16_t pattern_connected[] = {800, 400};

enum led_mode { MODE_OFF, MODE_PAIRING, MODE_LOST, MODE_LOW_BATTERY };

static struct k_work_delayable led_work;

/* Shared with event listeners (other threads) */
static atomic_t reset_requested;
static atomic_t show_connected;
static atomic_t low_battery;
static atomic_val_t disconnected_at_ms; /* uptime of last disconnect; 0 = boot */

/* Owned by the work handler */
static const uint16_t *pattern;
static size_t pattern_len;
static size_t step;

static void led_set(bool on) { gpio_pin_set_dt(&led, on ? 1 : 0); }

static bool is_active(void) { return zmk_activity_get_state() == ZMK_ACTIVITY_ACTIVE; }

static void set_pattern(const uint16_t *p, size_t len) {
    LOG_DBG("pattern %s",
            p == pattern_pairing     ? "pairing"
            : p == pattern_lost      ? "lost"
            : p == pattern_connected ? "connected"
                                     : "low battery");
    pattern = p;
    pattern_len = len;
    step = 0;
}

/*
 * Pick the pattern for the current state. Returns false if the LED should
 * stay off; *recheck_ms is set when the state must be re-evaluated later.
 */
static bool choose_pattern(int64_t *recheck_ms) {
    *recheck_ms = 0;

    if (atomic_cas(&show_connected, 1, 0)) {
        set_pattern(pattern_connected, ARRAY_SIZE(pattern_connected));
        return true;
    }

    if (!zmk_split_bt_peripheral_is_connected()) {
        if (!zmk_split_bt_peripheral_is_bonded()) {
            set_pattern(pattern_pairing, ARRAY_SIZE(pattern_pairing));
            return true;
        }
        /* Grace period: don't blink for short reconnects (e.g. after wake-up) */
        int64_t since = k_uptime_get() - (int64_t)atomic_get(&disconnected_at_ms);
        if (since < CONFIG_ZMK_STATUS_LED_LOST_GRACE_MS) {
            *recheck_ms = CONFIG_ZMK_STATUS_LED_LOST_GRACE_MS - since;
            return false;
        }
        set_pattern(pattern_lost, ARRAY_SIZE(pattern_lost));
        return true;
    }

    if (atomic_get(&low_battery)) {
        set_pattern(pattern_low_battery, ARRAY_SIZE(pattern_low_battery));
        return true;
    }

    return false;
}

static void led_work_handler(struct k_work *work) {
    if (!is_active()) {
        led_set(false);
        pattern = NULL;
        atomic_clear(&show_connected); /* would be stale by the next key press */
        return;
    }

    if (atomic_cas(&reset_requested, 1, 0)) {
        pattern = NULL;
    }

    if (pattern == NULL || step >= pattern_len) {
        int64_t recheck_ms;
        if (!choose_pattern(&recheck_ms)) {
            led_set(false);
            pattern = NULL;
            if (recheck_ms > 0) {
                k_work_schedule(&led_work, K_MSEC(recheck_ms));
            }
            return;
        }
    }

    led_set((step % 2) == 0);
    k_work_schedule(&led_work, K_MSEC(pattern[step]));
    step++;
}

static void request_update(void) {
    atomic_set(&reset_requested, 1);
    k_work_reschedule(&led_work, K_NO_WAIT);
}

static int status_led_listener(const zmk_event_t *eh) {
    const struct zmk_split_peripheral_status_changed *split =
        as_zmk_split_peripheral_status_changed(eh);
    if (split) {
        LOG_DBG("split connected=%d bonded=%d", split->connected,
                zmk_split_bt_peripheral_is_bonded());
        if (split->connected) {
            atomic_set(&show_connected, 1);
        } else {
            atomic_set(&disconnected_at_ms, (atomic_val_t)k_uptime_get());
        }
        request_update();
        return ZMK_EV_EVENT_BUBBLE;
    }

    const struct zmk_battery_state_changed *battery = as_zmk_battery_state_changed(eh);
    if (battery) {
        LOG_DBG("battery %d%%", battery->state_of_charge);
        bool low = battery->state_of_charge > 0 &&
                   battery->state_of_charge < CONFIG_ZMK_STATUS_LED_LOW_BATTERY_PERCENT;
        if (atomic_set(&low_battery, low) != low) {
            request_update();
        }
        return ZMK_EV_EVENT_BUBBLE;
    }

    const struct zmk_activity_state_changed *activity = as_zmk_activity_state_changed(eh);
    if (activity) {
        LOG_DBG("activity state %d", activity->state);
        if (activity->state != ZMK_ACTIVITY_ACTIVE) {
            /* Switch off right now: on SLEEP, ZMK powers off right after this event */
            led_set(false);
        }
        request_update();
        return ZMK_EV_EVENT_BUBBLE;
    }

    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(status_led, status_led_listener);
ZMK_SUBSCRIPTION(status_led, zmk_split_peripheral_status_changed);
ZMK_SUBSCRIPTION(status_led, zmk_battery_state_changed);
ZMK_SUBSCRIPTION(status_led, zmk_activity_state_changed);

static int status_led_init(void) {
    if (!gpio_is_ready_dt(&led)) {
        LOG_ERR("Status LED GPIO not ready");
        return -ENODEV;
    }
    int err = gpio_pin_configure_dt(&led, GPIO_OUTPUT_INACTIVE);
    if (err) {
        LOG_ERR("Failed to configure status LED (%d)", err);
        return err;
    }
    k_work_init_delayable(&led_work, led_work_handler);
#if CONFIG_ZMK_STATUS_LED_SELFTEST_MS > 0
    LOG_INF("selftest: LED on for %d ms", CONFIG_ZMK_STATUS_LED_SELFTEST_MS);
    led_set(true);
    k_work_schedule(&led_work, K_MSEC(CONFIG_ZMK_STATUS_LED_SELFTEST_MS));
    return 0;
#endif
    /*
     * First evaluation only after the grace period: right after boot the
     * bond information isn't loaded from flash yet, so the half would
     * briefly look "not bonded" and flash the pairing pattern.
     */
    k_work_schedule(&led_work, K_MSEC(CONFIG_ZMK_STATUS_LED_LOST_GRACE_MS));
    return 0;
}

SYS_INIT(status_led_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
