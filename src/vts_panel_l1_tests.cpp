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

#include "vts_panel.h"

#include <algorithm>
#include <array>

using com::rdk::hal::videodecoder::DynamicRange;

UT_ADD_TEST_TO_GROUP(VTS_L1_PANEL, UT_TESTS_L1)

class VTS_L1_PANEL : public UTCore
{
public:
    VTS_L1_PANEL() : UTCore() {}
    ~VTS_L1_PANEL() override = default;

    void SetUp() override
    {
        android::ProcessState::self()->startThreadPool();
        PANEL_GET_CAPABILITIES(mCapabilities);
    }

    // Restores calibration mode and closes any controller left open by a failed assertion,
    // so later runs do not inherit the state.
    void TearDown() override
    {
        if (mOpenController != nullptr)
        {
            if (mCalibrationEnabled)
            {
                bool disabled = false;
                mOpenController->enableCalibrationMode(false, &disabled);
            }
            bool stopped = false;
            mOpenController->stop(&stopped);
            bool closed = false;
            gPanelOutput->close(mOpenController, &closed);
            mOpenController = nullptr;
        }
    }

protected:
    bool openStarted(android::sp<IPanelOutputController>& controller)
    {
        mControllerListener = new PanelOutputControllerListener();
        Status status = gPanelOutput->open(mControllerListener, &controller);
        if (!status.isOk() || controller == nullptr)
        {
            return false;
        }
        mOpenController = controller;
        bool started = false;
        status = controller->start(&started);
        return status.isOk() && started;
    }

    void stopClose(const android::sp<IPanelOutputController>& controller)
    {
        bool stopped = false;
        PANEL_STOP_SUCCESS(controller, stopped);
        bool closed = false;
        PANEL_CLOSE_SUCCESS(controller, closed);
        mOpenController = nullptr;
    }

    // Records successful transitions so TearDown can restore calibration mode after a failed assertion.
    Status setCalibrationMode(const android::sp<IPanelOutputController>& controller, bool enabled, bool* result)
    {
        Status status = controller->enableCalibrationMode(enabled, result);
        if (status.isOk() && *result)
        {
            mCalibrationEnabled = enabled;
        }
        return status;
    }

    void expectException(const Status& status, int32_t exception)
    {
        UT_ASSERT_FALSE(status.isOk());
        UT_ASSERT_EQUAL(status.exceptionCode(), exception);
    }

    // Opens the controller without starting it, for state-gating negative tests.
    bool openStopped(android::sp<IPanelOutputController>& controller)
    {
        mControllerListener = new PanelOutputControllerListener();
        Status status = gPanelOutput->open(mControllerListener, &controller);
        if (!status.isOk() || controller == nullptr)
        {
            return false;
        }
        mOpenController = controller;
        return true;
    }

    void closeStopped(const android::sp<IPanelOutputController>& controller)
    {
        bool closed = false;
        PANEL_CLOSE_SUCCESS(controller, closed);
        mOpenController = nullptr;
    }

    Capabilities mCapabilities;
    android::sp<PanelOutputControllerListener> mControllerListener;
    android::sp<IPanelOutputController> mOpenController;
    bool mCalibrationEnabled = false;
};

/**
 * @brief Validates the Panel service capabilities against the HFP.
 *
 * This test ensures that the service reports the panel dimensions, feature
 * flags, PQ parameters, refresh rates, source families, dynamic ranges, and
 * colour temperatures declared by the platform HFP.
 *
 * **Test Group ID:** 01@n
 * **Test Case ID:** 001@n
 * **Priority:** High@n
 *
 * **Pre-Conditions:** Panel HAL is initialized and the Panel HFP is loaded.@n
 * **Dependencies:** gPanelOutput and gPanel_hfp must be valid.@n
 * **User Interaction:** None@n
 *
 * **Test Procedure:**@n
 * | Step | Action | Input | Expected Result | Remarks |@n
 * |01|Call getCapabilities()|N/A|Capabilities are returned successfully|Mandatory step|@n
 * |02|Compare scalar properties|HFP panel properties|Returned values match the HFP|Panel identity|@n
 * |03|Validate advertised lists|HFP capability lists|All HFP values are supported|Capability coverage|@n
 */
UT_ADD_TEST(VTS_L1_PANEL, getCapabilities_pos)
{
    UT_ASSERT_TRUE(mCapabilities.panelType == gPanel_hfp.panelType);
    UT_ASSERT_EQUAL(mCapabilities.pixelWidth, gPanel_hfp.pixelWidth);
    UT_ASSERT_EQUAL(mCapabilities.pixelHeight, gPanel_hfp.pixelHeight);
    UT_ASSERT_EQUAL(mCapabilities.widthCm, gPanel_hfp.widthCm);
    UT_ASSERT_EQUAL(mCapabilities.heightCm, gPanel_hfp.heightCm);
    UT_ASSERT_EQUAL(mCapabilities.frameRateMatchingSupported, gPanel_hfp.frameRateMatchingSupported);
    for (const PQParameter parameter : gPanel_hfp.supportedPQParameters)
    {
        UT_ASSERT_TRUE(std::find(mCapabilities.supportedPQParameters.begin(),
            mCapabilities.supportedPQParameters.end(), parameter) != mCapabilities.supportedPQParameters.end());
    }
    for (const double refreshRateHz : gPanel_hfp.supportedRefreshRatesHz)
    {
        UT_ASSERT_TRUE(std::find(mCapabilities.supportedRefreshRatesHz.begin(),
            mCapabilities.supportedRefreshRatesHz.end(), refreshRateHz) !=
            mCapabilities.supportedRefreshRatesHz.end());
    }
    for (const auto& source : gPanel_hfp.supportedAVSources)
    {
        UT_ASSERT_TRUE(panelHasSourceType(mCapabilities.supportedAVSources, source.type));
    }
    for (const DynamicRange dynamicRange : gPanel_hfp.supportedDynamicRanges)
    {
        UT_ASSERT_TRUE(std::find(mCapabilities.supportedDynamicRanges.begin(),
            mCapabilities.supportedDynamicRanges.end(), dynamicRange) !=
            mCapabilities.supportedDynamicRanges.end());
    }
    for (const auto& colourTemperature : gPanel_hfp.supportedColourTemperatures)
    {
        UT_ASSERT_TRUE(std::find(mCapabilities.supportedColourTemperatures.begin(),
            mCapabilities.supportedColourTemperatures.end(), colourTemperature) !=
            mCapabilities.supportedColourTemperatures.end());
    }
}

/**
 * @brief Validates that capability lists do not advertise unsupported values.
 *
 * **Test Group ID:** 01@n
 * **Test Case ID:** 012@n
 * **Priority:** High@n
 *
 * **Pre-Conditions:** Panel HAL is initialized and the Panel HFP is loaded. AISR is not listed in the HFP.@n
 * **Dependencies:** gPanel_hfp and getCapabilities().@n
 * **User Interaction:** None@n
 *
 * **Test Procedure:**@n
 * | Step | Action | Input | Expected Result | Remarks |@n
 * |01|Confirm AISR is absent from the HFP|HFP PQ list|AISR is absent|Precondition|@n
 * |02|Check advertised PQ parameters|PQParameter::AISR|AISR is not advertised|Negative capability|@n
 * |03|Check advertised refresh rates|-1.0 Hz|Rate is not advertised|Negative capability|@n
 * |04|Check advertised source families|Unknown source type|Source type is not advertised|Negative capability|@n
 */
UT_ADD_TEST(VTS_L1_PANEL, getCapabilities_neg)
{
    UT_ASSERT_TRUE_FATAL(std::find(gPanel_hfp.supportedPQParameters.begin(),
        gPanel_hfp.supportedPQParameters.end(), PQParameter::AISR) == gPanel_hfp.supportedPQParameters.end());
    UT_ASSERT_TRUE(std::find(mCapabilities.supportedPQParameters.begin(),
        mCapabilities.supportedPQParameters.end(), PQParameter::AISR) == mCapabilities.supportedPQParameters.end());
    UT_ASSERT_TRUE(std::find(mCapabilities.supportedRefreshRatesHz.begin(),
        mCapabilities.supportedRefreshRatesHz.end(), -1.0) == mCapabilities.supportedRefreshRatesHz.end());
    UT_ASSERT_FALSE(panelHasSourceType(mCapabilities.supportedAVSources, "NOT_A_SOURCE"));
}

/**
 * @brief Validates Panel event-listener registration lifecycle.
 *
 * This test ensures a listener is registered once, duplicate registration is
 * rejected by a false result, and the listener can be unregistered.
 *
 * **Test Group ID:** 01@n
 * **Test Case ID:** 002@n
 * **Priority:** High@n
 *
 * **Pre-Conditions:** Panel HAL is initialized.@n
 * **Dependencies:** gPanelOutput must be valid.@n
 * **User Interaction:** None@n
 *
 * **Test Procedure:**@n
 * | Step | Action | Input | Expected Result | Remarks |@n
 * |01|Create an event listener|PanelOutputEventListener|Listener is valid|Mandatory step|@n
 * |02|Register listener|Listener|Registration succeeds|First registration|@n
 * |03|Register listener again|Same listener|Call succeeds and returns false|Duplicate handling|@n
 * |04|Unregister listener|Same listener|Unregistration succeeds|Cleanup|@n
 */
UT_ADD_TEST(VTS_L1_PANEL, registerAndUnregisterListener_pos)
{
    android::sp<PanelOutputEventListener> listener = new PanelOutputEventListener();
    bool registered = false;
    PANEL_REGISTER_EVENT_SUCCESS(listener, registered);

    Status status;
    registered = true;
    status = gPanelOutput->registerListener(listener, &registered);
    UT_ASSERT_TRUE(status.isOk());
    UT_ASSERT_FALSE(registered);

    bool unregistered = false;
    status = gPanelOutput->unregisterListener(listener, &unregistered);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_TRUE(unregistered);
}

/**
 * @brief Validates rejected listener registration and unregistration.
 *
 * **Test Group ID:** 01@n
 * **Test Case ID:** 013@n
 * **Priority:** High@n
 *
 * **Pre-Conditions:** Panel HAL is initialized.@n
 * **Dependencies:** gPanelOutput must be valid.@n
 * **User Interaction:** None@n
 *
 * **Test Procedure:**@n
 * | Step | Action | Input | Expected Result | Remarks |@n
 * |01|Register a null listener|nullptr|EX_NULL_POINTER is returned|Invalid input|@n
 * |02|Unregister a listener that was never registered|Listener|Call succeeds and returns false|Not found|@n
 */
UT_ADD_TEST(VTS_L1_PANEL, registerAndUnregisterListener_neg)
{
    bool registered = true;
    Status status = gPanelOutput->registerListener(android::sp<IPanelOutputEventListener>(), &registered);
    expectException(status, Status::EX_NULL_POINTER);

    android::sp<PanelOutputEventListener> listener = new PanelOutputEventListener();
    bool unregistered = true;
    status = gPanelOutput->unregisterListener(listener, &unregistered);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_FALSE(unregistered);
}

/**
 * @brief Validates Panel controller lifecycle transitions.
 *
 * This test verifies that an opened controller begins in STOPPED, transitions
 * to STARTED after start(), and can be stopped and closed.
 *
 * **Test Group ID:** 01@n
 * **Test Case ID:** 003@n
 * **Priority:** High@n
 *
 * **Pre-Conditions:** Panel HAL is initialized and not exclusively open.@n
 * **Dependencies:** gPanelOutput must be valid.@n
 * **User Interaction:** None@n
 *
 * **Test Procedure:**@n
 * | Step | Action | Input | Expected Result | Remarks |@n
 * |01|Open Panel output|Controller listener|Non-null controller returned|Exclusive control|@n
 * |02|Get initial state|Controller|State is STOPPED|Initial lifecycle state|@n
 * |03|Start controller|Controller|Start succeeds and state becomes STARTED|Lifecycle transition|@n
 * |04|Stop and close|Controller|Both operations succeed|Cleanup|@n
 */
UT_ADD_TEST(VTS_L1_PANEL, openStartGetStateStopClose_pos)
{
    mControllerListener = new PanelOutputControllerListener();
    android::sp<IPanelOutputController> controller;
    PANEL_OPEN_SUCCESS(mControllerListener, controller);

    State state;
    PANEL_GET_STATE(controller, state);
    UT_ASSERT_EQUAL_FATAL(state, State::STOPPED);

    bool started = false;
    PANEL_START_SUCCESS(controller, started);
    PANEL_GET_STATE(controller, state);
    UT_ASSERT_EQUAL(state, State::STARTED);
    stopClose(controller);
}

/**
 * @brief Validates invalid Panel controller lifecycle requests.
 *
 * This test verifies that stop() from STOPPED and start() from STARTED fail
 * with EX_ILLEGAL_STATE, a second open is rejected while exclusively owned, and
 * close() is rejected while STARTED. A stale controller close reports false, and
 * null listener or controller arguments report EX_NULL_POINTER.
 *
 * **Test Group ID:** 01@n
 * **Test Case ID:** 011@n
 * **Priority:** High@n
 *
 * **Pre-Conditions:** Panel HAL is initialized and not exclusively open.@n
 * **Dependencies:** gPanelOutput must be valid.@n
 * **User Interaction:** None@n
 *
 * **Test Procedure:**@n
 * | Step | Action | Input | Expected Result | Remarks |@n
 * |01|Open controller|Controller listener|Controller is returned in STOPPED state|Setup|@n
 * |02|Call stop()|STOPPED controller|EX_ILLEGAL_STATE|Invalid transition|@n
 * |03|Start controller and call start() again|STARTED controller|EX_ILLEGAL_STATE|Invalid transition|@n
 * |04|Open again|Second listener|EX_ILLEGAL_STATE|Exclusive ownership|@n
 * |05|Close while STARTED|Controller|EX_ILLEGAL_STATE|Invalid state|@n
 * |06|Stop and close|Controller|Cleanup succeeds|Cleanup|@n
 * |07|Close the same controller again|Stale controller|Call succeeds and returns false|Stale handle|@n
 * |08|Open with a null listener|nullptr|EX_NULL_POINTER is returned|Invalid input|@n
 * |09|Close a null controller|nullptr|EX_NULL_POINTER is returned|Invalid input|@n
 */
UT_ADD_TEST(VTS_L1_PANEL, openStartGetStateStopClose_neg)
{
    android::sp<IPanelOutputController> nullController;
    android::sp<PanelOutputControllerListener> nullListener;
    android::sp<IPanelOutputController> unopened;
    expectException(gPanelOutput->open(nullListener, &unopened), Status::EX_NULL_POINTER);
    bool nullClosed = true;
    expectException(gPanelOutput->close(nullController, &nullClosed), Status::EX_NULL_POINTER);

    mControllerListener = new PanelOutputControllerListener();
    android::sp<IPanelOutputController> controller;
    PANEL_OPEN_SUCCESS(mControllerListener, controller);
    mOpenController = controller;

    bool stopped = true;
    PANEL_STOP_FAILURE(controller, stopped, Status::EX_ILLEGAL_STATE);

    bool started = false;
    PANEL_START_SUCCESS(controller, started);
    started = true;
    PANEL_START_FAILURE(controller, started, Status::EX_ILLEGAL_STATE);

    android::sp<PanelOutputControllerListener> secondListener = new PanelOutputControllerListener();
    android::sp<IPanelOutputController> second;
    PANEL_OPEN_FAILURE(secondListener, second, Status::EX_ILLEGAL_STATE);
    UT_ASSERT_TRUE(second == nullptr);

    bool closed = true;
    expectException(gPanelOutput->close(controller, &closed), Status::EX_ILLEGAL_STATE);

    stopClose(controller);
    Status status = gPanelOutput->close(controller, &closed);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_FALSE(closed);
}

/**
 * @brief Validates Panel enabled-state control.
 *
 * This test reads the enabled state, changes it, confirms the new value, and
 * restores the original state before closing the controller.
 *
 * **Test Group ID:** 01@n
 * **Test Case ID:** 005@n
 * **Priority:** High@n
 *
 * **Pre-Conditions:** Panel controller can be started.@n
 * **Dependencies:** Panel output must support controller lifecycle APIs.@n
 * **User Interaction:** None@n
 *
 * **Test Procedure:**@n
 * | Step | Action | Input | Expected Result | Remarks |@n
 * |01|Open and start controller|N/A|Controller is STARTED|Setup|@n
 * |02|Get enabled state|Controller|Current state is returned|Baseline|@n
 * |03|Set inverse enabled state|Boolean inverse|Update succeeds|State change|@n
 * |04|Get and restore enabled state|Controller|Changed value is observed and original is restored|Cleanup|@n
 */
UT_ADD_TEST(VTS_L1_PANEL, enabledState_pos)
{
    android::sp<IPanelOutputController> controller;
    UT_ASSERT_TRUE_FATAL(openStarted(controller));
    bool enabled = false;
    Status status = controller->getEnabled(&enabled);
    UT_ASSERT_TRUE_FATAL(status.isOk());

    status = controller->setEnabled(!enabled);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    bool actual = enabled;
    status = controller->getEnabled(&actual);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_EQUAL(actual, !enabled);

    status = controller->setEnabled(enabled);
    UT_ASSERT_TRUE(status.isOk());
    stopClose(controller);
}

/**
 * @brief Validates that enabled-state APIs are rejected while the controller is STOPPED.
 *
 * **Test Group ID:** 01@n
 * **Test Case ID:** 014@n
 * **Priority:** High@n
 *
 * **Pre-Conditions:** Panel HAL is initialized and the controller is opened but not started.@n
 * **Dependencies:** IPanelOutputController enabled-state APIs.@n
 * **User Interaction:** None@n
 *
 * **Test Procedure:**@n
 * | Step | Action | Input | Expected Result | Remarks |@n
 * |01|Open controller|Controller listener|Controller is STOPPED|Setup|@n
 * |02|Get enabled state|Controller|EX_ILLEGAL_STATE is returned|Invalid state|@n
 * |03|Set enabled state|true|EX_ILLEGAL_STATE is returned|Invalid state|@n
 * |04|Close controller|Controller|Close succeeds|Cleanup|@n
 */
UT_ADD_TEST(VTS_L1_PANEL, enabledState_neg)
{
    android::sp<IPanelOutputController> controller;
    UT_ASSERT_TRUE_FATAL(openStopped(controller));
    bool enabled = false;
    expectException(controller->getEnabled(&enabled), Status::EX_ILLEGAL_STATE);
    expectException(controller->setEnabled(true), Status::EX_ILLEGAL_STATE);
    closeStopped(controller);
}

/**
 * @brief Validates picture-mode get, default, and set operations.
 *
 * This test selects a valid picture-mode context from the live service
 * capabilities, reads current and default modes, then applies the returned
 * current configuration.
 *
 * **Test Group ID:** 01@n
 * **Test Case ID:** 006@n
 * **Priority:** High@n
 *
 * **Pre-Conditions:** Panel controller can be started and exposes a picture-mode context.@n
 * **Dependencies:** getCapabilities(), IPanelOutputController lifecycle APIs.@n
 * **User Interaction:** None@n
 *
 * **Test Procedure:**@n
 * | Step | Action | Input | Expected Result | Remarks |@n
 * |01|Open and start controller|N/A|Controller is STARTED|Setup|@n
 * |02|Get picture modes|Valid source and dynamic range|One current mode is returned|Live configuration|@n
 * |03|Get default picture modes|Same query|One default mode is returned|Default configuration|@n
 * |04|Set returned picture mode|Current configuration|Set succeeds|Valid update|@n
 * |05|Stop and close|Controller|Cleanup succeeds|Cleanup|@n
 */
UT_ADD_TEST(VTS_L1_PANEL, pictureModes_pos)
{
    android::sp<IPanelOutputController> controller;
    UT_ASSERT_TRUE_FATAL(openStarted(controller));
    const PictureModeConfiguration configuration = panelFirstPictureMode(mCapabilities);
    const std::vector<PictureModeConfiguration> requested {configuration};
    std::vector<PictureModeConfiguration> returned;
    bool result = false;                           

    Status status = controller->getPictureModes(requested, &returned, &result);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_TRUE_FATAL(result);
    UT_ASSERT_EQUAL_FATAL(returned.size(), requested.size());

    std::vector<PictureModeConfiguration> defaults;
    status = controller->getDefaultPictureModes(requested, &defaults, &result);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_TRUE_FATAL(result);
    UT_ASSERT_EQUAL_FATAL(defaults.size(), requested.size());

    status = controller->setPictureModes(returned, &result);
    UT_ASSERT_TRUE(status.isOk());
    UT_ASSERT_TRUE(result);
    stopClose(controller);
}

/**
 * @brief Validates that picture-mode APIs reject STOPPED use and empty lists.
 *
 * **Test Group ID:** 01@n
 * **Test Case ID:** 015@n
 * **Priority:** High@n
 *
 * **Pre-Conditions:** Panel controller can be opened, started, and exposes a picture-mode context.@n
 * **Dependencies:** getPictureModes(), getDefaultPictureModes(), setPictureModes().@n
 * **User Interaction:** None@n
 *
 * **Test Procedure:**@n
 * | Step | Action | Input | Expected Result | Remarks |@n
 * |01|Open controller without starting it|Valid picture mode|Controller is STOPPED|Setup|@n
 * |02|Call each picture-mode API|Valid picture mode|EX_ILLEGAL_STATE is returned|Invalid state|@n
 * |03|Close controller|Controller|Close succeeds|Cleanup|@n
 * |04|Open and start controller|N/A|Controller is STARTED|Setup|@n
 * |05|Call each picture-mode API|Empty list|EX_ILLEGAL_ARGUMENT is returned|Invalid input|@n
 * |06|Stop and close|Controller|Cleanup succeeds|Cleanup|@n
 */
UT_ADD_TEST(VTS_L1_PANEL, pictureModes_neg)
{
    const PictureModeConfiguration pictureMode = panelFirstPictureMode(mCapabilities);
    const std::vector<PictureModeConfiguration> pictureModes {pictureMode};
    std::vector<PictureModeConfiguration> returnedModes;
    bool result = false;

    android::sp<IPanelOutputController> controller;
    UT_ASSERT_TRUE_FATAL(openStopped(controller));
    expectException(controller->getPictureModes(pictureModes, &returnedModes, &result),
        Status::EX_ILLEGAL_STATE);
    expectException(controller->getDefaultPictureModes(pictureModes, &returnedModes, &result),
        Status::EX_ILLEGAL_STATE);
    expectException(controller->setPictureModes(pictureModes, &result), Status::EX_ILLEGAL_STATE);
    closeStopped(controller);

    UT_ASSERT_TRUE_FATAL(openStarted(controller));
    const std::vector<PictureModeConfiguration> emptyModes;
    expectException(controller->getPictureModes(emptyModes, &returnedModes, &result),
        Status::EX_ILLEGAL_ARGUMENT);
    expectException(controller->getDefaultPictureModes(emptyModes, &returnedModes, &result),
        Status::EX_ILLEGAL_ARGUMENT);
    expectException(controller->setPictureModes(emptyModes, &result), Status::EX_ILLEGAL_ARGUMENT);

    PictureModeConfiguration invalidRange = pictureMode;
    invalidRange.dynamicRange = static_cast<DynamicRange>(99);
    const std::vector<PictureModeConfiguration> invalidModes {invalidRange};
    expectException(controller->getPictureModes(invalidModes, &returnedModes, &result),
        Status::EX_ILLEGAL_ARGUMENT);
    expectException(controller->getDefaultPictureModes(invalidModes, &returnedModes, &result),
        Status::EX_ILLEGAL_ARGUMENT);
    expectException(controller->setPictureModes(invalidModes, &result), Status::EX_ILLEGAL_ARGUMENT);
    stopClose(controller);
}

/**
 * @brief Validates PQ parameter reads, defaults, capabilities, and writes.
 *
 * This test obtains a valid selector from live capabilities, reads current and
 * default values, verifies every HFP-declared PQ capability, and writes the
 * returned current PQ configuration.
 *
 * **Test Group ID:** 01@n
 * **Test Case ID:** 007@n
 * **Priority:** High@n
 *
 * **Pre-Conditions:** Panel controller can be started and HFP is loaded.@n
 * **Dependencies:** Panel capabilities and supported PQ parameter declarations.@n
 * **User Interaction:** None@n
 *
 * **Test Procedure:**@n
 * | Step | Action | Input | Expected Result | Remarks |@n
 * |01|Open and start controller|N/A|Controller is STARTED|Setup|@n
 * |02|Get current PQ values|Valid selector|Current configuration is returned|Read path|@n
 * |03|Get default PQ values|Valid selector|Default configuration is returned|Default path|@n
 * |04|Get PQ capabilities|Each HFP PQ parameter|Parameter is reported supported|HFP validation|@n
 * |05|Set current PQ values|Returned configuration|SUCCESS is returned|Write path|@n
 * |06|Stop and close|Controller|Cleanup succeeds|Cleanup|@n
 */
UT_ADD_TEST(VTS_L1_PANEL, pqParametersAndCapabilities_pos)
{
    android::sp<IPanelOutputController> controller;
    UT_ASSERT_TRUE_FATAL(openStarted(controller));
    const PictureModeConfiguration pictureMode = panelFirstPictureMode(mCapabilities);
    const PQParameterSelector selector = panelFirstPQSelector(mCapabilities, pictureMode);
    const std::vector<PQParameterSelector> selectors {selector};
    std::vector<PQParameterConfiguration> current;
    std::vector<PQParameterConfiguration> defaults;
    bool result = false;

    Status status = controller->getPQParameters(selectors, &current, &result);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_TRUE_FATAL(result);
    UT_ASSERT_EQUAL_FATAL(current.size(), selectors.size());

    status = controller->getDefaultPQParameters(selectors, &defaults, &result);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_TRUE_FATAL(result);
    UT_ASSERT_EQUAL_FATAL(defaults.size(), selectors.size());

    for (const PQParameter parameter : gPanel_hfp.supportedPQParameters)
    {
        PQParameterCapabilities capabilities;
        status = controller->getPQParameterCapabilities(parameter, &capabilities);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_EQUAL_FATAL(capabilities.pqParameter, parameter);
        UT_ASSERT_TRUE(capabilities.isSupported);
    }

    ErrorCode errorCode;
    status = controller->setPQParameters(current, &errorCode);
    UT_ASSERT_TRUE(status.isOk());
    UT_ASSERT_EQUAL(errorCode, ErrorCode::SUCCESS);
    stopClose(controller);
}

/**
 * @brief Validates PQ parameter APIs reject STOPPED use, empty lists, and unsupported parameters.
 *
 * **Test Group ID:** 01@n
 * **Test Case ID:** 016@n
 * **Priority:** High@n
 *
 * **Pre-Conditions:** Panel controller can be opened and started. AISR is not listed in the HFP.@n
 * **Dependencies:** getPQParameters(), getDefaultPQParameters(), setPQParameters(), getPQParameterCapabilities().@n
 * **User Interaction:** None@n
 *
 * **Test Procedure:**@n
 * | Step | Action | Input | Expected Result | Remarks |@n
 * |01|Open controller without starting it|Valid selector|Controller is STOPPED|Setup|@n
 * |02|Call PQ read and write APIs|Valid selector|EX_ILLEGAL_STATE is returned|Invalid state|@n
 * |03|Close controller|Controller|Close succeeds|Cleanup|@n
 * |04|Open and start controller|N/A|Controller is STARTED|Setup|@n
 * |05|Call PQ read and write APIs|Empty lists|EX_ILLEGAL_ARGUMENT is returned|Invalid input|@n
 * |06|Get capabilities for AISR|PQParameter::AISR|Call succeeds, parameter echoed, isSupported is false|Unsupported parameter|@n
 * |07|Stop and close|Controller|Cleanup succeeds|Cleanup|@n
 */
UT_ADD_TEST(VTS_L1_PANEL, pqParametersAndCapabilities_neg)
{
    const PictureModeConfiguration pictureMode = panelFirstPictureMode(mCapabilities);
    const PQParameterSelector selector = panelFirstPQSelector(mCapabilities, pictureMode);
    const std::vector<PQParameterSelector> selectors {selector};
    std::vector<PQParameterConfiguration> values;
    PQParameterCapabilities capabilities;
    ErrorCode errorCode = ErrorCode::SUCCESS;
    bool result = false;

    android::sp<IPanelOutputController> controller;
    UT_ASSERT_TRUE_FATAL(openStopped(controller));
    expectException(controller->getPQParameters(selectors, &values, &result), Status::EX_ILLEGAL_STATE);
    expectException(controller->getDefaultPQParameters(selectors, &values, &result), Status::EX_ILLEGAL_STATE);
    expectException(controller->getPQParameterCapabilities(selector.pqParameter, &capabilities),
        Status::EX_ILLEGAL_STATE);
    PQParameterConfiguration stoppedConfiguration;
    stoppedConfiguration.selector = selector;
    const std::vector<PQParameterConfiguration> stoppedValues {stoppedConfiguration};
    expectException(controller->setPQParameters(stoppedValues, &errorCode), Status::EX_ILLEGAL_STATE);
    closeStopped(controller);

    UT_ASSERT_TRUE_FATAL(openStarted(controller));
    const std::vector<PQParameterSelector> emptySelectors;
    const std::vector<PQParameterConfiguration> emptyValues;
    expectException(controller->getPQParameters(emptySelectors, &values, &result), Status::EX_ILLEGAL_ARGUMENT);
    expectException(controller->getDefaultPQParameters(emptySelectors, &values, &result),
        Status::EX_ILLEGAL_ARGUMENT);
    expectException(controller->setPQParameters(emptyValues, &errorCode), Status::EX_ILLEGAL_ARGUMENT);

    PQParameterSelector invalidParameter = selector;
    invalidParameter.pqParameter = static_cast<PQParameter>(99);
    const std::vector<PQParameterSelector> invalidSelectors {invalidParameter};
    expectException(controller->getPQParameters(invalidSelectors, &values, &result),
        Status::EX_ILLEGAL_ARGUMENT);
    expectException(controller->getDefaultPQParameters(invalidSelectors, &values, &result),
        Status::EX_ILLEGAL_ARGUMENT);
    PQParameterConfiguration invalidConfiguration;
    invalidConfiguration.selector = invalidParameter;
    const std::vector<PQParameterConfiguration> invalidValues {invalidConfiguration};
    expectException(controller->setPQParameters(invalidValues, &errorCode), Status::EX_ILLEGAL_ARGUMENT);

    UT_ASSERT_TRUE_FATAL(std::find(gPanel_hfp.supportedPQParameters.begin(),
        gPanel_hfp.supportedPQParameters.end(), PQParameter::AISR) == gPanel_hfp.supportedPQParameters.end());
    Status status = controller->getPQParameterCapabilities(PQParameter::AISR, &capabilities);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_EQUAL(capabilities.pqParameter, PQParameter::AISR);
    UT_ASSERT_FALSE(capabilities.isSupported);
    stopClose(controller);
}

/**
 * @brief Validates refresh-rate and frame-rate-matching controls.
 *
 * This test reads the refresh rate, applies a service-supported rate, verifies
 * it, and toggles frame-rate matching when the capability is supported.
 *
 * **Test Group ID:** 01@n
 * **Test Case ID:** 008@n
 * **Priority:** High@n
 *
 * **Pre-Conditions:** Panel controller can be started.@n
 * **Dependencies:** Panel capabilities must provide refresh-rate information.@n
 * **User Interaction:** None@n
 *
 * **Test Procedure:**@n
 * | Step | Action | Input | Expected Result | Remarks |@n
 * |01|Open and start controller|N/A|Controller is STARTED|Setup|@n
 * |02|Get refresh rate|Controller|Current rate is returned|Read path|@n
 * |03|Set a supported refresh rate|Live capability value|Set succeeds and value is observable|Rate control|@n
 * |04|Toggle frame-rate matching|Inverse current value|Toggle succeeds when supported|Conditional capability|@n
 * |05|Restore and close|Controller|Original setting restored and cleanup succeeds|Cleanup|@n
 */
UT_ADD_TEST(VTS_L1_PANEL, refreshRateAndFrameRateMatching_pos)
{
    android::sp<IPanelOutputController> controller;
    UT_ASSERT_TRUE_FATAL(openStarted(controller));
    double refreshRate = 0.0;
    Status status = controller->getRefreshRate(&refreshRate);
    UT_ASSERT_TRUE_FATAL(status.isOk());

    if (!mCapabilities.supportedRefreshRatesHz.empty())
    {
        bool result = false;
        const double supportedRate = mCapabilities.supportedRefreshRatesHz.front();
        status = controller->setRefreshRate(supportedRate, &result);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_TRUE_FATAL(result);
        status = controller->getRefreshRate(&refreshRate);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_EQUAL(refreshRate, supportedRate);
    }

    if (mCapabilities.frameRateMatchingSupported)
    {
        bool enabled = false;
        status = controller->getFrameRateMatching(&enabled);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        bool result = false;
        status = controller->setFrameRateMatching(!enabled, &result);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_TRUE_FATAL(result);
        status = controller->setFrameRateMatching(enabled, &result);
        UT_ASSERT_TRUE(status.isOk());
        UT_ASSERT_TRUE(result);
    }
    stopClose(controller);
}

/**
 * @brief Validates refresh-rate and frame-rate-matching rejections.
 *
 * This test verifies that refresh-rate and frame-rate-matching APIs reject
 * STOPPED use, and that an unsupported refresh rate is rejected without
 * changing the current rate.
 *
 * **Test Group ID:** 01@n
 * **Test Case ID:** 017@n
 * **Priority:** High@n
 *
 * **Pre-Conditions:** Panel controller can be opened and started.@n
 * **Dependencies:** Panel capabilities must provide supported refresh rates.@n
 * **User Interaction:** None@n
 *
 * **Test Procedure:**@n
 * | Step | Action | Input | Expected Result | Remarks |@n
 * |01|Open controller without starting it|N/A|Controller is STOPPED|Setup|@n
 * |02|Call each refresh and frame-rate API|Valid arguments|EX_ILLEGAL_STATE is returned|Invalid state|@n
 * |03|Close controller|Controller|Close succeeds|Cleanup|@n
 * |04|Open and start controller|N/A|Controller is STARTED|Setup|@n
 * |05|Read baseline refresh rate|Controller|Baseline rate is returned|Baseline|@n
 * |06|Set a rate that is not advertised|-1.0 Hz|Call succeeds and returns false|Rejection|@n
 * |07|Read refresh rate|Controller|Rate equals the baseline|No change|@n
 * |08|Stop and close|Controller|Cleanup succeeds|Cleanup|@n
 */
UT_ADD_TEST(VTS_L1_PANEL, refreshRateAndFrameRateMatching_neg)
{
    android::sp<IPanelOutputController> controller;
    UT_ASSERT_TRUE_FATAL(openStopped(controller));
    double rate = 0.0;
    bool flag = false;
    expectException(controller->getRefreshRate(&rate), Status::EX_ILLEGAL_STATE);
    expectException(controller->setRefreshRate(-1.0, &flag), Status::EX_ILLEGAL_STATE);
    expectException(controller->getFrameRateMatching(&flag), Status::EX_ILLEGAL_STATE);
    expectException(controller->setFrameRateMatching(true, &flag), Status::EX_ILLEGAL_STATE);
    closeStopped(controller);

    UT_ASSERT_TRUE_FATAL(openStarted(controller));
    double baseline = 0.0;
    Status status = controller->getRefreshRate(&baseline);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    status = controller->setRefreshRate(-1.0, &flag);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_FALSE(flag);

    double current = 0.0;
    status = controller->getRefreshRate(&current);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_EQUAL(current, baseline);
    stopClose(controller);
}

/**
 * @brief Validates video source override and video property queries.
 *
 * This test applies a source from a valid picture-mode context and verifies
 * source override, active source, dynamic range, frame-rate, and resolution
 * queries are accepted while the controller is STARTED.
 *
 * **Test Group ID:** 01@n
 * **Test Case ID:** 009@n
 * **Priority:** High@n
 *
 * **Pre-Conditions:** Panel controller can be started and exposes a valid picture-mode context.@n
 * **Dependencies:** Panel source and video property APIs.@n
 * **User Interaction:** None@n
 *
 * **Test Procedure:**@n
 * | Step | Action | Input | Expected Result | Remarks |@n
 * |01|Open and start controller|N/A|Controller is STARTED|Setup|@n
 * |02|Set source override|Valid capability source|Set succeeds|Source control|@n
 * |03|Get video properties|Controller|All calls succeed; frame rate and resolution contain two values|Video state|@n
 * |04|Stop and close|Controller|Cleanup succeeds|Cleanup|@n
 */
UT_ADD_TEST(VTS_L1_PANEL, videoSourceAndVideoProperties_pos)
{
    android::sp<IPanelOutputController> controller;
    UT_ASSERT_TRUE_FATAL(openStarted(controller));
    const PictureModeConfiguration pictureMode = panelFirstPictureMode(mCapabilities);
    PanelSource originalOverride;
    Status status = controller->getVideoSourceOverride(&originalOverride);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    status = controller->setVideoSourceOverride(pictureMode.source);
    UT_ASSERT_TRUE_FATAL(status.isOk());

    PanelSource overrideSource;
    PanelSource videoSource;
    DynamicRange dynamicRange;
    std::array<int32_t, 2> frameRate;
    std::array<int32_t, 2> resolution;
    status = controller->getVideoSourceOverride(&overrideSource);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_EQUAL(overrideSource.type, pictureMode.source.type);
    status = controller->getVideoSource(&videoSource);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    status = controller->getDynamicRange(&dynamicRange);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    status = controller->getVideoFrameRate(&frameRate);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_EQUAL(frameRate.size(), 2);
    status = controller->getVideoResolution(&resolution);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_EQUAL(resolution.size(), 2);
    status = controller->setVideoSourceOverride(originalOverride);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    stopClose(controller);
}

/**
 * @brief Validates that video source and video property APIs are rejected while STOPPED.
 *
 * **Test Group ID:** 01@n
 * **Test Case ID:** 018@n
 * **Priority:** High@n
 *
 * **Pre-Conditions:** Panel controller is opened but not started.@n
 * **Dependencies:** Panel source override and video property APIs.@n
 * **User Interaction:** None@n
 *
 * **Test Procedure:**@n
 * | Step | Action | Input | Expected Result | Remarks |@n
 * |01|Open controller without starting it|N/A|Controller is STOPPED|Setup|@n
 * |02|Get and set source override|Source|EX_ILLEGAL_STATE is returned|Invalid state|@n
 * |03|Get video source, dynamic range, frame rate, and resolution|Output parameters|EX_ILLEGAL_STATE is returned|Invalid state|@n
 * |04|Close controller|Controller|Close succeeds|Cleanup|@n
 */
UT_ADD_TEST(VTS_L1_PANEL, videoSourceAndVideoProperties_neg)
{
    android::sp<IPanelOutputController> controller;
    UT_ASSERT_TRUE_FATAL(openStopped(controller));
    PanelSource source;
    DynamicRange dynamicRange;
    std::array<int32_t, 2> frameRate;
    std::array<int32_t, 2> resolution;
    expectException(controller->getVideoSourceOverride(&source), Status::EX_ILLEGAL_STATE);
    expectException(controller->setVideoSourceOverride(source), Status::EX_ILLEGAL_STATE);
    expectException(controller->getVideoSource(&source), Status::EX_ILLEGAL_STATE);
    expectException(controller->getDynamicRange(&dynamicRange), Status::EX_ILLEGAL_STATE);
    expectException(controller->getVideoFrameRate(&frameRate), Status::EX_ILLEGAL_STATE);
    expectException(controller->getVideoResolution(&resolution), Status::EX_ILLEGAL_STATE);
    closeStopped(controller);
}

/**
 * @brief Validates calibration-mode transitions.
 *
 * This test confirms calibration mode is disabled initially, enables it,
 * verifies the enabled state, then disables it before cleanup.
 *
 * **Test Group ID:** 01@n
 * **Test Case ID:** 010@n
 * **Priority:** High@n
 *
 * **Pre-Conditions:** Panel controller can be started.@n
 * **Dependencies:** Calibration-mode and controller lifecycle APIs.@n
 * **User Interaction:** None@n
 *
 * **Test Procedure:**@n
 * | Step | Action | Input | Expected Result | Remarks |@n
 * |01|Open and start controller|N/A|Controller is STARTED|Setup|@n
 * |02|Get calibration mode|Controller|Mode is disabled initially|Default state|@n
 * |03|Enable calibration mode|true|Operation succeeds and mode becomes enabled|Transition|@n
 * |04|Disable calibration mode|false|Operation succeeds|Restore state|@n
 * |05|Stop and close|Controller|Cleanup succeeds|Cleanup|@n
 */
UT_ADD_TEST(VTS_L1_PANEL, calibrationMode_pos)
{
    android::sp<IPanelOutputController> controller;
    UT_ASSERT_TRUE_FATAL(openStarted(controller));
    bool calibrationMode = true;
    Status status = controller->getCalibrationMode(&calibrationMode);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_FALSE_FATAL(calibrationMode);

    bool result = false;
    status = setCalibrationMode(controller, true, &result);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_TRUE_FATAL(result);
    status = controller->getCalibrationMode(&calibrationMode);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_TRUE(calibrationMode);

    status = setCalibrationMode(controller, false, &result);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_TRUE(result);
    stopClose(controller);
}

/**
 * @brief Validates calibration mode is rejected while STOPPED and repeated requests report no change.
 *
 * **Test Group ID:** 01@n
 * **Test Case ID:** 019@n
 * **Priority:** High@n
 *
 * **Pre-Conditions:** Panel controller can be opened and started.@n
 * **Dependencies:** getCalibrationMode() and enableCalibrationMode().@n
 * **User Interaction:** None@n
 *
 * **Test Procedure:**@n
 * | Step | Action | Input | Expected Result | Remarks |@n
 * |01|Open controller without starting it|N/A|Controller is STOPPED|Setup|@n
 * |02|Get and enable calibration mode|Controller|EX_ILLEGAL_STATE is returned|Invalid state|@n
 * |03|Close controller|Controller|Close succeeds|Cleanup|@n
 * |04|Open and start controller|N/A|Controller is STARTED|Setup|@n
 * |05|Enable calibration mode|true|Mode changes and returns true|Transition|@n
 * |06|Enable again|true|Call succeeds and returns false|No change|@n
 * |07|Disable calibration mode|false|Mode changes and returns true|Transition|@n
 * |08|Disable again|false|Call succeeds and returns false|No change|@n
 * |09|Stop and close|Controller|Cleanup succeeds|Cleanup|@n
 */
UT_ADD_TEST(VTS_L1_PANEL, calibrationMode_neg)
{
    android::sp<IPanelOutputController> controller;
    UT_ASSERT_TRUE_FATAL(openStopped(controller));
    bool flag = false;
    expectException(controller->getCalibrationMode(&flag), Status::EX_ILLEGAL_STATE);
    expectException(controller->enableCalibrationMode(true, &flag), Status::EX_ILLEGAL_STATE);
    closeStopped(controller);

    UT_ASSERT_TRUE_FATAL(openStarted(controller));
    bool result = false;
    Status status = setCalibrationMode(controller, true, &result);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_TRUE_FATAL(result);

    status = controller->enableCalibrationMode(true, &result);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_FALSE(result);

    status = setCalibrationMode(controller, false, &result);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_TRUE_FATAL(result);

    status = controller->enableCalibrationMode(false, &result);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_FALSE(result);
    stopClose(controller);
}
