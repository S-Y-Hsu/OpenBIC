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

#ifndef SHELL_PLAT_CLOCK_H
#define SHELL_PLAT_CLOCK_H

#include <shell/shell.h>

/* `clock status get all` / `clock status clear all`, also used by astrid_power steps_on.
 * Return 0, or the first error.
 */
int clock_status_get_all(const struct shell *shell);
int clock_status_clear_all(const struct shell *shell);

#endif
