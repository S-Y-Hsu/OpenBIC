/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <drivers/pwm.h>
#include <logging/log.h>
#include "plat_hwmon.h"
#include "plat_class.h"

LOG_MODULE_REGISTER(plat_hwmon);

#define MAX_FAN_DUTY_VALUE 100
/* PWM6 is clocked by APB2 (96MHz): 96MHz / 3840 = 25kHz */
#define PWM_PERIOD 3840

static const struct device *pwm6_dev;

void init_pwm_dev(void)
{
	LOG_INF("FAN PWM init");
	pwm6_dev = device_get_binding("PWM_6");

	if (pwm6_dev == NULL)
		LOG_ERR("FAN_6 PWM6 init failed due to device not found");
}

int ast_pwm_set(int duty, uint32_t port)
{
	if (pwm6_dev == NULL) {
		LOG_ERR("FAN_6 PWM6 dev not found!");
		return 1;
	}

	if (duty < 0 || duty > MAX_FAN_DUTY_VALUE) {
		LOG_ERR("Invalid PWM duty %d", duty);
		return 1;
	}

	if (port != PWM_PORT6) {
		LOG_ERR("Invalid PWM port %d", port);
		return 1;
	}

	LOG_INF("Set PWM port %d , duty %d", port, duty);
	//dev, pwm, period, pulse, flags
	pwm_pin_set_cycles(pwm6_dev, port, PWM_PERIOD, (PWM_PERIOD * duty / 100), 0);
	return 0;
}

/* only the EVB has a fan controlled by MMC */
void plat_set_fan_duty(int duty)
{
	if (get_asic_board_id() != ASIC_BOARD_ID_EVB) {
		return;
	}

	ast_pwm_set(duty, PWM_PORT6);
}
