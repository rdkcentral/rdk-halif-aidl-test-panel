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

#include "vts_panel_init.h"

#include <binder/IServiceManager.h>
#include <ut_log.h>
#include <utils/String16.h>

#include "com/rdk/hal/panel/IPanelOutput.h"
#include "vts_panel_helper_functions.h"
#include "vts_panel_parse_hfp.h"

android::sp<IPanelOutput> gPanelOutput;

UT_status_t VTS_PANEL_init()
{
    gPanelOutput = android::interface_cast<IPanelOutput>(
        android::defaultServiceManager()->getService(android::String16(IPanelOutput::serviceName().c_str())));
    if (gPanelOutput == nullptr)
    {
        UT_LOG_ERROR("Panel Output service not available");
        return UT_STATUS_FAILURE;
    }
    if (vts_panel_parse_hfp() != UT_STATUS_OK)
    {
        UT_LOG_ERROR("Failed to process the Panel HFP file");
        return UT_STATUS_FAILURE;
    }
    return UT_STATUS_OK;
}

void VTS_PANEL_destroy()
{
    gPanelOutput.clear();
}
