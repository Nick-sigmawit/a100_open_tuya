// A100 V0.6 U6: SC7A20H, independent of the CST816X on I2C0.
#include "tuya_cloud_types.h"
#if BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855
#include "tal_api.h"
#include "tkl_gpio.h"
#include "tkl_i2c.h"
#include "tkl_pinmux.h"
#include "a100_shake.h"

#define BUS TUYA_I2C_NUM_1
#define SENSOR 0x19
#define INT1 TUYA_GPIO_NUM_44
static SEM_HANDLE signal;
static THREAD_HANDLE worker;
static MUTEX_HANDLE bus_lock;
static bool suspended, configured;

typedef struct {
    int baseline, side;
    unsigned crossings;
    uint32_t edge, fired;
} shake_detector_t;

static bool shake_sample(shake_detector_t *d, int x, int y, int z, uint32_t ms)
{
    // 10-bit signed axes, 1 g = 256. Update gravity only near rest.
    int power = x*x + y*y + z*z;
    if (power >= 65536 - 6400 && power <= 65536 + 6400)
        d->baseline = d->baseline ? d->baseline + ((power - d->baseline) >> 6) : power;
    if (ms - d->fired < 400) return false;
    int delta = power - (d->baseline ? d->baseline : 65536);
    int side = delta > 16384 ? 1 : delta < -16384 ? -1 : 0;
    if (ms - d->edge > 400) {
        d->side = 0;
        d->crossings = 0;
    }
    if (!side || side == d->side || (!d->side && side < 0)) return false;
    d->edge = ms;
    d->side = side;
    if (++d->crossings < 5) return false; // high, low, high, low, high
    d->side = 0;
    d->crossings = 0;
    d->fired = ms;
    return true;
}

static int axis(const uint8_t *raw)
{
    return (int16_t)(raw[0] | (raw[1] << 8)) >> 6;
}

static bool sensor_write(uint8_t reg, uint8_t value)
{
    uint8_t cmd[] = {reg, value};
    return tkl_i2c_master_send(BUS, SENSOR, cmd, sizeof(cmd), false) == OPRT_OK;
}

static bool sensor_read(uint8_t reg, uint8_t *buf, unsigned n)
{
    return tkl_i2c_master_send(BUS, SENSOR, &reg, 1, true) == OPRT_OK &&
           tkl_i2c_master_receive(BUS, SENSOR, buf, n, false) == OPRT_OK;
}

static bool configure(void)
{
    static const uint8_t settings[][2] = {
        {0x20,0x47}, {0x21,0x31}, {0x22,0x40}, {0x23,0x88},
        {0x24,0}, {0x30,0x2a}, {0x32,1}, {0x33,0}
    };
    uint8_t id = 0;
    for (int n = 0; n < 5; n++) {
        sensor_write(0x68, 0xa5);
        tal_system_sleep(20);
        if (!sensor_read(0x0f, &id, 1) || id != 0x11) continue;
        unsigned j = 0;
        while (j < sizeof(settings)/sizeof(settings[0]) && sensor_write(settings[j][0], settings[j][1])) j++;
        if (j == sizeof(settings)/sizeof(settings[0])) {
            PR_NOTICE("A100 shake SC7A20H ready id=0x11");
            return true;
        }
    }
    PR_WARN("A100 shake unavailable id=0x%02x", id);
    return false;
}

static void motion_irq(void *arg)
{
    tal_semaphore_post(signal);
}

static void sample_task(void *arg)
{
    tal_system_sleep(500);
    TUYA_IIC_BASE_CFG_T cfg = {.role=TUYA_IIC_MODE_MASTER, .speed=TUYA_IIC_BUS_SPEED_100K,
                               .addr_width=TUYA_IIC_ADDRESS_7BIT};
    if (tkl_io_pinmux_config(TUYA_IO_PIN_42, TUYA_IIC1_SCL) ||
        tkl_io_pinmux_config(TUYA_IO_PIN_43, TUYA_IIC1_SDA) || tkl_i2c_init(BUS, &cfg)) {
        PR_WARN("A100 shake I2C1 init failed");
        return;
    }
    TUYA_GPIO_BASE_CFG_T pin = {.mode=TUYA_GPIO_PULLUP, .direct=TUYA_GPIO_INPUT};
    TUYA_GPIO_IRQ_T irq = {.mode=TUYA_GPIO_IRQ_FALL, .cb=motion_irq};
    if (tkl_gpio_init(INT1, &pin) || tkl_gpio_irq_init(INT1, &irq) || tkl_gpio_irq_enable(INT1))
        PR_WARN("A100 shake IRQ unavailable, polling");
    shake_detector_t detector = {0};
    unsigned errors = 0;
    for (;;) {
        tal_semaphore_wait(signal, 10);
        bool trigger = false;
        uint8_t raw[6] = {0};
        tal_mutex_lock(bus_lock);
        if (suspended) {
            tal_mutex_unlock(bus_lock);
            tal_system_sleep(100);
            continue;
        }
        if (!configured) {
            configured = configure();
            detector = (shake_detector_t){0};
            errors = 0;
        }
        if (configured) {
            if (sensor_read(0xa8, raw, sizeof(raw))) {
                errors = 0;
                trigger = shake_sample(&detector, axis(raw), axis(raw+2), axis(raw+4), tal_system_get_millisecond());
            } else if (++errors >= 3) {
                configured = false;
            }
        }
        bool retry = !configured;
        tal_mutex_unlock(bus_lock);
        if (trigger) a100_media_on_shake();
        if (retry) tal_system_sleep(10000);
    }
}

void a100_shake_suspend(bool suspend)
{
    if (!bus_lock) return;
    tal_mutex_lock(bus_lock);
    suspended = suspend;
    if (suspend && configured) {
        sensor_write(0x20, 0);
        configured = false;
    }
    tal_mutex_unlock(bus_lock);
}

void a100_shake_init(void)
{
    THREAD_CFG_T cfg = {.thrdname="a100_shake", .stackDepth=4096, .priority=THREAD_PRIO_2};
    if (tal_mutex_create_init(&bus_lock) || tal_semaphore_create_init(&signal, 0, 1) ||
        tal_thread_create_and_start(&worker, NULL, NULL, sample_task, NULL, &cfg))
        PR_WARN("A100 shake worker unavailable");
}
#endif
