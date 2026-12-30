"""Host simulation for A100 charger polling, using the board and app C functions."""
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


class ChargeTests(unittest.TestCase):
    def test_poll(self):
        board = (ROOT / "boards/T5AI/TUYA_T5AI_BOARD_JD9855/a100_power.c").read_text()
        app = (ROOT / "apps/tuya.ai/your_chat_bot/src/battery/app_battery.c").read_text()
        code = """
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#define BOARD_CHOICE_TUYA_T5AI_BOARD_JD9855 1
enum { OPRT_OK, OPRT_COM_ERROR };
enum { TDL_CHG_DISCHARGE, TDL_CHG_CHARGING, TDL_CHG_FULL };
enum { BOARD_BATTERY_CHARGE_PIN, BOARD_BATTERY_FULL_PIN, TUYA_GPIO_LEVEL_LOW=0 };
typedef int OPERATE_RET, TDD_POWER_DEV_HANDLE_T, TDL_CHG_STATE_E, TUYA_GPIO_LEVEL_E;
static int sg_pwr, sg_battery_percentage, sg_is_charging, polls, adc, reports;
static uint32_t fake_clock = UINT32_MAX - 450;
#define tal_system_get_millisecond() fake_clock
static void tal_system_sleep(unsigned ms) {
    fake_clock += ms;
    if (polls == 22 && ms > 5) {
        assert(adc == 2 && reports == 6);
        exit(0);
    }
}
static int tkl_gpio_read(int pin, int *level) {
    int state = polls == 1 || polls == 3 ? 1 : polls >= 4 ? 2 : 0;
    if (polls == 5) return OPRT_COM_ERROR;
    *level = state != pin + 1;
    return 0;
}
"""
        code += board[board.index("static OPERATE_RET charger_state"):board.index("OPERATE_RET a100_register_power")]
        code += """
static int tdl_power_charger_get_state(int dev, int *st) {
    static uint32_t prev;
    if (polls) assert(fake_clock - prev == 100);
    prev = fake_clock;
    int rc = charger_state(dev, st);
    polls++;
    return rc;
}
static int tdl_power_battery_get_percent(int dev, uint8_t *pct) {
    assert(polls == 0 || polls == 20);
    adc++;
    *pct = 70;
    return 0;
}
static void app_dp_power_update(int pct, int state) {
    int expected[] = {0,1,0,1,2,2};
    assert(reports < 6 && state == expected[reports]);
    assert(pct == ((reports == 0 || reports == 5) ? 70 : -1));
    reports++;
}
"""
        code += """
static int shutdowns;
static void a100_low_shutdown(void) { ++shutdowns; }
"""
        code += app[app.index("static unsigned power_snapshot"):app.index("static void __battery_refresh") - len("#endif\n\n")]
        code += app[app.index("static void __battery_refresh"):app.index("#else\nstatic void __battery_timer_cb")]
        code += """
#endif
int main(void) {
    power_policy(true, 4, 0);
    assert(a100_power_snapshot() >> 16 == 5);
    fake_clock += 4999;
    power_policy(false, -1, 0);
    assert(!shutdowns);
    power_policy(false, -1, 1);
    assert(!(a100_power_snapshot() >> 16));
    power_policy(false, -1, 0);
    assert(!(a100_power_snapshot() & 255));
    power_policy(true, 5, 0);
    assert((a100_power_snapshot() & 255) == 6 && !(a100_power_snapshot() >> 16));
    power_policy(true, 4, 0);
    power_policy(true, 4, 0);
    assert(!(a100_power_snapshot() >> 16));
    power_policy(true, -1, 0);
    assert(!(a100_power_snapshot() & 255));
    for (int i=0; i<3; ++i) {
        fake_clock += 2000;
        power_policy(true, 4, 0);
    }
    assert(a100_power_snapshot() >> 16 == 5);
    fake_clock += 5000;
    power_policy(false, -1, 0);
    assert(shutdowns == 1);
    power_policy(true, 70, 0);
    a100_power_task(NULL);
    return 1;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "charge"
            subprocess.run(["cc", "-std=c11", "-x", "c", "-", "-o", binary],
                           input=code, text=True, check=True)
            subprocess.run([binary], cwd=tmp, check=True, timeout=3)
