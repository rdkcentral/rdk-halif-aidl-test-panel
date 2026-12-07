/*
 * If not stated otherwise in this file or this component's LICENSE file the
 * following copyright and licenses apply:
 *
 * Copyright 2026 RDK Management
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
*/

#include <ut.h>
#include <ut_log.h>

#include "vts_panel_init.h"

int main(int argc, char** argv)
{
    UT_init(argc, argv);
    UT_LOG_INFO("BUILD_TIMESTAMP: %s", BUILD_TIMESTAMP);
    UT_LOG_INFO("AIDL HALIF Version: %s", RDK_HALIF_AIDL_VERSION);
    UT_LOG_INFO("VTS Panel HALIF Test Version: %s", PANEL_VERSION);

    if (VTS_PANEL_init() != UT_STATUS_OK)
    {
        return UT_STATUS_FAILURE;
    }
    const UT_status_t result = UT_run_tests();
    VTS_PANEL_destroy();
    return result;
}
