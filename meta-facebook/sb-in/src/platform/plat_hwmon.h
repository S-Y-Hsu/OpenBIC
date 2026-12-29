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

#ifndef PLAT_HWMON_H
#define PLAT_HWMON_H

#include <stdint.h>

#define PWM_PORT6 6
#define FAN_DUTY_DC_ON 65
#define FAN_DUTY_DC_OFF 0

void init_pwm_dev(void);
int ast_pwm_set(int duty, uint32_t port);
void plat_set_fan_duty(int duty);

#endif
