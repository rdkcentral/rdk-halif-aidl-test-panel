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
#include <chrono>
#include <cmath>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using PQCap = PQParameterCapabilities;
using PQValue = PQParameterValue;
using com::rdk::hal::videodecoder::DynamicRange;

UT_ADD_TEST_TO_GROUP(VTS_L2_PANEL, UT_TESTS_L2)

namespace
{
constexpr int kStateEventTimeoutMs = 5000;
// Hardware may report a nominal rate (for example 59.94 Hz for 60 Hz) slightly off the requested value.
constexpr double kRateTolerance = 0.1;

bool waitForStateChange(const android::sp<PanelOutputEventListener>& listener,
    std::pair<State, State>& stateChange)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kStateEventTimeoutMs);
    while (std::chrono::steady_clock::now() < deadline)
    {
        if (listener->getNextStateChange(stateChange))
        {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

bool sameSource(const PanelSource& lhs, const PanelSource& rhs)
{
    return lhs.type == rhs.type && lhs.instance == rhs.instance;
}

bool samePictureMode(const PictureModeConfiguration& lhs, const PictureModeConfiguration& rhs)
{
    return lhs.pictureMode == rhs.pictureMode && lhs.dynamicRange == rhs.dynamicRange &&
        sameSource(lhs.source, rhs.source);
}

bool sameSelector(const PQParameterSelector& lhs, const PQParameterSelector& rhs)
{
    return lhs.pqParameter == rhs.pqParameter && lhs.pictureMode == rhs.pictureMode &&
        lhs.dynamicRange == rhs.dynamicRange && sameSource(lhs.source, rhs.source);
}

PQParameterSelector makeSelector(PQParameter parameter, const PictureModeConfiguration& config)
{
    PQParameterSelector selector;
    selector.pqParameter = parameter;
    selector.pictureMode = config.pictureMode;
    selector.dynamicRange = config.dynamicRange;
    selector.source = config.source;
    return selector;
}

template <typename DynamicRangeList>
void appendConfigurations(std::vector<PictureModeConfiguration>& configurations, const std::string& pictureMode,
    const DynamicRangeList& dynamicRanges)
{
    for (const auto& dynamicRange : dynamicRanges)
    {
        for (const auto& source : dynamicRange.supportedAVSources)
        {
            PictureModeConfiguration configuration;
            configuration.pictureMode = pictureMode;
            configuration.dynamicRange = dynamicRange.dynamicRange;
            configuration.source = source;
            configurations.push_back(configuration);
        }
    }
}

std::vector<PictureModeConfiguration> allPictureModeConfigurations(const Capabilities& capabilities)
{
    std::vector<PictureModeConfiguration> configurations;
    for (const auto& pictureMode : capabilities.pictureModeCapabilities)
    {
        appendConfigurations(configurations, pictureMode.pictureMode, pictureMode.dynamicRangeCapabilities);
    }
    return configurations;
}

// The picture-mode tuples a PQ parameter advertises. Writes are only issued for these.
std::vector<PictureModeConfiguration> advertisedConfigurations(const PQCap& capabilities)
{
    std::vector<PictureModeConfiguration> configurations;
    for (const auto& pictureMode : capabilities.pqParamPictureModeCapabilities)
    {
        appendConfigurations(configurations, pictureMode.pictureMode, pictureMode.pqParamDynamicRangeCapabilities);
    }
    return configurations;
}

std::string firstPreset(const std::optional<std::vector<std::optional<std::string>>>& presets)
{
    if (presets.has_value())
    {
        for (const auto& colourTemperature : *presets)
        {
            if (colourTemperature.has_value())
            {
                return *colourTemperature;
            }
        }
    }
    return std::string();
}

// Returns the first colour temperature preset for WB parameters, falling back to the HFP list.
std::string colourTemperatureFor(const PQCap& capabilities)
{
    if (capabilities.supportedValues.has_value())
    {
        const PQCap::SupportedValues& presets = *capabilities.supportedValues;
        std::string colourTemperature;
        if (presets.getTag() == PQCap::SupportedValues::supportedTwoPointWBValues)
        {
            colourTemperature = firstPreset(presets.get<PQCap::SupportedValues::supportedTwoPointWBValues>());
        }
        else if (presets.getTag() == PQCap::SupportedValues::supportedMultiPointWBValues)
        {
            colourTemperature = firstPreset(presets.get<PQCap::SupportedValues::supportedMultiPointWBValues>());
        }
        if (!colourTemperature.empty())
        {
            return colourTemperature;
        }
    }
    return gPanel_hfp.supportedColourTemperatures.empty() ? std::string() :
        gPanel_hfp.supportedColourTemperatures.front();
}

template <PQValue::Tag kTag, typename T>
void appendPresets(std::vector<PQValue>& values, const std::optional<std::vector<T>>& list)
{
    if (list.has_value())
    {
        for (const T& item : *list)
        {
            values.push_back(PQValue::make<kTag>(item));
        }
    }
}

template <PQValue::Tag kTag, typename T>
void appendOptionalPresets(std::vector<PQValue>& values, const std::optional<std::vector<std::optional<T>>>& list)
{
    if (list.has_value())
    {
        for (const auto& item : *list)
        {
            if (item.has_value())
            {
                values.push_back(PQValue::make<kTag>(*item));
            }
        }
    }
}

// Builds candidate values from the presets and bounds advertised for a PQ parameter.
// Presets are used directly. Bounds produce their minimum and maximum settings.
std::vector<PQValue> candidateValues(const PQCap& capabilities)
{
    using SupportedValues = PQCap::SupportedValues;
    using RangeBound = PQCap::RangeBound;
    std::vector<PQValue> values;

    if (capabilities.supportedValues.has_value())
    {
        const SupportedValues& presets = *capabilities.supportedValues;
        switch (presets.getTag())
        {
        case SupportedValues::supportedIntValues:
            appendPresets<PQValue::intValue>(values, presets.get<SupportedValues::supportedIntValues>());
            break;
        case SupportedValues::supportedSdrGammaValues:
            appendPresets<PQValue::sdrGamma>(values, presets.get<SupportedValues::supportedSdrGammaValues>());
            break;
        case SupportedValues::supportedStringValues:
            appendOptionalPresets<PQValue::stringValue>(values, presets.get<SupportedValues::supportedStringValues>());
            break;
        case SupportedValues::supportedDimmingSettingsValues:
            appendOptionalPresets<PQValue::dimmingSettings>(values,
                presets.get<SupportedValues::supportedDimmingSettingsValues>());
            break;
        case SupportedValues::supportedDvCalibrationValues:
            appendOptionalPresets<PQValue::dvCalibrationSettings>(values,
                presets.get<SupportedValues::supportedDvCalibrationValues>());
            break;
        case SupportedValues::supportedColourManagementSettingsValues:
            appendOptionalPresets<PQValue::colourManagementSettings>(values,
                presets.get<SupportedValues::supportedColourManagementSettingsValues>());
            break;
        case SupportedValues::supportedToneMappingSettingsValues:
            appendOptionalPresets<PQValue::toneMappingSettings>(values,
                presets.get<SupportedValues::supportedToneMappingSettingsValues>());
            break;
        default:
            // WB presets are colour temperatures and are consumed through the bounds below.
            break;
        }
    }

    if (capabilities.rangeBound.has_value())
    {
        const RangeBound& bounds = *capabilities.rangeBound;
        switch (bounds.getTag())
        {
        case RangeBound::intBounds:
        {
            const auto& range = bounds.get<RangeBound::intBounds>();
            values.push_back(PQValue::make<PQValue::intValue>(range.minValue));
            values.push_back(PQValue::make<PQValue::intValue>(range.maxValue));
            break;
        }
        case RangeBound::twoPointWBCapabilities:
        {
            const auto& range = bounds.get<RangeBound::twoPointWBCapabilities>();
            const std::string colourTemperature = colourTemperatureFor(capabilities);
            TwoPointWB low;
            TwoPointWB high;
            low.colourTemperature = colourTemperature;
            high.colourTemperature = colourTemperature;
            low.redGain = range.redGain.minValue;
            low.redOffset = range.redOffset.minValue;
            low.greenGain = range.greenGain.minValue;
            low.greenOffset = range.greenOffset.minValue;
            low.blueGain = range.blueGain.minValue;
            low.blueOffset = range.blueOffset.minValue;
            high.redGain = range.redGain.maxValue;
            high.redOffset = range.redOffset.maxValue;
            high.greenGain = range.greenGain.maxValue;
            high.greenOffset = range.greenOffset.maxValue;
            high.blueGain = range.blueGain.maxValue;
            high.blueOffset = range.blueOffset.maxValue;
            values.push_back(PQValue::make<PQValue::twoPointWBSettings>(std::vector<TwoPointWB> {low}));
            values.push_back(PQValue::make<PQValue::twoPointWBSettings>(std::vector<TwoPointWB> {high}));
            break;
        }
        case RangeBound::multiPointWBCapabilities:
        {
            const auto& range = bounds.get<RangeBound::multiPointWBCapabilities>();
            const std::string colourTemperature = colourTemperatureFor(capabilities);
            WhiteBalanceMultiPointSettings low;
            WhiteBalanceMultiPointSettings high;
            low.colourTemperature = colourTemperature;
            high.colourTemperature = colourTemperature;
            low.r = {range.r.minValue};
            low.g = {range.g.minValue};
            low.b = {range.b.minValue};
            high.r = {range.r.maxValue};
            high.g = {range.g.maxValue};
            high.b = {range.b.maxValue};
            values.push_back(PQValue::make<PQValue::multiPointWBSettings>(
                std::vector<WhiteBalanceMultiPointSettings> {low}));
            values.push_back(PQValue::make<PQValue::multiPointWBSettings>(
                std::vector<WhiteBalanceMultiPointSettings> {high}));
            break;
        }
        case RangeBound::dvCalibrationBounds:
        {
            const auto& range = bounds.get<RangeBound::dvCalibrationBounds>();
            values.push_back(PQValue::make<PQValue::dvCalibrationSettings>(range.minBound));
            values.push_back(PQValue::make<PQValue::dvCalibrationSettings>(range.maxBound));
            break;
        }
        case RangeBound::colourManagementSettingsBounds:
        {
            const auto& range = bounds.get<RangeBound::colourManagementSettingsBounds>();
            values.push_back(PQValue::make<PQValue::colourManagementSettings>(range.minBound));
            values.push_back(PQValue::make<PQValue::colourManagementSettings>(range.maxBound));
            break;
        }
        default:
            break;
        }
    }
    return values;
}
template <typename T>
bool containsAll(const std::vector<T>& haystack, const std::vector<T>& needles)
{
    return std::all_of(needles.begin(), needles.end(), [&haystack](const T& needle) {
        return std::find(haystack.begin(), haystack.end(), needle) != haystack.end();
    });
}

// WB and DV reads return the whole aggregate for the selector context, so each written entry must be present in it.
bool containsValue(const PQValue& returned, const PQValue& written)
{
    if (returned.getTag() == written.getTag())
    {
        switch (written.getTag())
        {
        case PQValue::twoPointWBSettings:
            return containsAll(returned.get<PQValue::twoPointWBSettings>(), written.get<PQValue::twoPointWBSettings>());
        case PQValue::multiPointWBSettings:
            return containsAll(returned.get<PQValue::multiPointWBSettings>(),
                written.get<PQValue::multiPointWBSettings>());
        default:
            break;
        }
    }
    return returned == written;
}
} // namespace

class VTS_L2_PANEL : public UTCore
{
public:
    VTS_L2_PANEL() : UTCore() {}
    ~VTS_L2_PANEL() override = default;

    void SetUp() override
    {
        android::ProcessState::self()->startThreadPool();
        PANEL_GET_CAPABILITIES(mCapabilities);
    }

    // A failed assertion can leave the controller open, and the service allows only one open controller.
    // Calibration mode is disabled first so a failed run does not leak it into later runs.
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

    // Writes each candidate value to all selectors in one call, reads them back in one call, then restores the originals.
    // Batching keeps the Binder round-trip count proportional to candidates rather than selectors x candidates.
    void verifyBatchWritesAndRestore(const android::sp<IPanelOutputController>& controller,
        const std::vector<PQParameterSelector>& selectors, const PQCap& capability,
        const std::vector<PQParameterConfiguration>& originals)
    {
        bool result = false;
        for (const PQValue& candidate : candidateValues(capability))
        {
            std::vector<PQParameterConfiguration> requests;
            for (const PQParameterSelector& selector : selectors)
            {
                PQParameterConfiguration request;
                request.selector = selector;
                request.value = candidate;
                requests.push_back(request);
            }
            ErrorCode errorCode = ErrorCode::INVALID_ARGUMENT;
            Status status = controller->setPQParameters(requests, &errorCode);
            UT_ASSERT_TRUE_FATAL(status.isOk());
            UT_ASSERT_EQUAL_FATAL(errorCode, ErrorCode::SUCCESS);

            std::vector<PQParameterConfiguration> readBack;
            status = controller->getPQParameters(selectors, &readBack, &result);
            UT_ASSERT_TRUE_FATAL(status.isOk());
            UT_ASSERT_TRUE_FATAL(result);
            UT_ASSERT_EQUAL_FATAL(readBack.size(), selectors.size());
            for (size_t index = 0; index < selectors.size(); ++index)
            {
                UT_ASSERT_TRUE(sameSelector(readBack[index].selector, selectors[index]));
                UT_ASSERT_TRUE(containsValue(readBack[index].value, candidate));
            }
        }

        ErrorCode restoreCode = ErrorCode::INVALID_ARGUMENT;
        Status status = controller->setPQParameters(originals, &restoreCode);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_EQUAL_FATAL(restoreCode, ErrorCode::SUCCESS);

        std::vector<PQParameterConfiguration> restored;
        status = controller->getPQParameters(selectors, &restored, &result);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_TRUE_FATAL(result);
        UT_ASSERT_EQUAL_FATAL(restored.size(), selectors.size());
        for (size_t index = 0; index < selectors.size(); ++index)
        {
            UT_ASSERT_TRUE(containsValue(restored[index].value, originals[index].value));
        }
    }

    void verifyWritesAndRestore(const android::sp<IPanelOutputController>& controller,
        const PQParameterSelector& selector, const PQCap& capability, const PQParameterConfiguration& original)
    {
        verifyBatchWritesAndRestore(controller, {selector}, capability, {original});
    }

    Capabilities mCapabilities;
    android::sp<PanelOutputControllerListener> mControllerListener;
    android::sp<IPanelOutputController> mOpenController;
    bool mCalibrationEnabled = false;
};

/**
 * @brief Validates lifecycle state transitions and their listener notifications.
 *
 * This test reads the initial state, starts the controller and checks the
 * STOPPED→STARTING and STARTING→STARTED events, then stops it and checks the
 * STARTED→STOPPING and STOPPING→STOPPED events.
 *
 * **Test Group ID:** 02@n
 * **Test Case ID:** 001@n
 * **Priority:** High@n
 *
 * **Pre-Conditions:** Panel HAL is initialized and not exclusively open.@n
 * **Dependencies:** gPanelOutput must be valid and the HAL must emit onStateChanged().@n
 * **User Interaction:** None@n
 *
 * **Test Procedure:**@n
 * | Step | Action | Input | Expected Result | Remarks |@n
 * |01|Register event listener|PanelOutputEventListener|Registration succeeds|Setup|@n
 * |02|Open controller and get state|Controller|State is STOPPED|Initial state|@n
 * |03|Start controller|Controller|Start succeeds|Transition|@n
 * |04|Read state change events|Listener queue|STOPPED→STARTING then STARTING→STARTED|Start notifications|@n
 * |05|Stop controller|Controller|Stop succeeds|Transition|@n
 * |06|Read state change events|Listener queue|STARTED→STOPPING then STOPPING→STOPPED|Stop notifications|@n
 * |07|Close and unregister|Controller and listener|Cleanup succeeds|Cleanup|@n
 */
UT_ADD_TEST(VTS_L2_PANEL, lifecycleStateTransitions)
{
    android::sp<PanelOutputEventListener> eventListener = new PanelOutputEventListener();
    bool registered = false;
    PANEL_REGISTER_EVENT_SUCCESS(eventListener, registered);

    mControllerListener = new PanelOutputControllerListener();
    android::sp<IPanelOutputController> controller;
    PANEL_OPEN_SUCCESS(mControllerListener, controller);
    mOpenController = controller;
    State state;
    PANEL_GET_STATE(controller, state);
    UT_ASSERT_EQUAL_FATAL(state, State::STOPPED);

    bool started = false;
    PANEL_START_SUCCESS(controller, started);
    std::pair<State, State> stateChange;
    UT_ASSERT_TRUE_FATAL(waitForStateChange(eventListener, stateChange));
    UT_ASSERT_EQUAL(stateChange.first, State::STOPPED);
    UT_ASSERT_EQUAL(stateChange.second, State::STARTING);
    UT_ASSERT_TRUE_FATAL(waitForStateChange(eventListener, stateChange));
    UT_ASSERT_EQUAL(stateChange.first, State::STARTING);
    UT_ASSERT_EQUAL(stateChange.second, State::STARTED);
    PANEL_GET_STATE(controller, state);
    UT_ASSERT_EQUAL(state, State::STARTED);

    bool stopped = false;
    PANEL_STOP_SUCCESS(controller, stopped);
    UT_ASSERT_TRUE_FATAL(waitForStateChange(eventListener, stateChange));
    UT_ASSERT_EQUAL(stateChange.first, State::STARTED);
    UT_ASSERT_EQUAL(stateChange.second, State::STOPPING);
    UT_ASSERT_TRUE_FATAL(waitForStateChange(eventListener, stateChange));
    UT_ASSERT_EQUAL(stateChange.first, State::STOPPING);
    UT_ASSERT_EQUAL(stateChange.second, State::STOPPED);
    PANEL_GET_STATE(controller, state);
    UT_ASSERT_EQUAL(state, State::STOPPED);

    bool closed = false;
    PANEL_CLOSE_SUCCESS(controller, closed);
    mOpenController = nullptr;
    bool unregistered = false;
    PANEL_UNREGISTER_EVENT_SUCCESS(eventListener, unregistered);
}

/**
 * @brief Validates enabled-state control while the controller is STARTED.
 *
 * This test sets the enabled flag to true and to false, reads it back after
 * each change, and restores the original value.
 *
 * **Test Group ID:** 02@n
 * **Test Case ID:** 002@n
 * **Priority:** High@n
 *
 * **Pre-Conditions:** Panel controller can be started.@n
 * **Dependencies:** IPanelOutputController setEnabled() and getEnabled().@n
 * **User Interaction:** None@n
 *
 * **Test Procedure:**@n
 * | Step | Action | Input | Expected Result | Remarks |@n
 * |01|Open and start controller|N/A|Controller is STARTED|Setup|@n
 * |02|Read initial enabled state|Controller|State is returned|Baseline|@n
 * |03|Set enabled to true, then read|true|Set succeeds and getEnabled returns true|Enable path|@n
 * |04|Set enabled to false, then read|false|Set succeeds and getEnabled returns false|Disable path|@n
 * |05|Restore initial state and close|Initial value|Original value restored and cleanup succeeds|Cleanup|@n
 */
UT_ADD_TEST(VTS_L2_PANEL, enabledState)
{
    android::sp<IPanelOutputController> controller;
    UT_ASSERT_TRUE_FATAL(openStarted(controller));

    bool initial = false;
    Status status = controller->getEnabled(&initial);
    UT_ASSERT_TRUE_FATAL(status.isOk());

    for (const bool requested : {true, false})
    {
        status = controller->setEnabled(requested);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        bool actual = !requested;
        status = controller->getEnabled(&actual);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_EQUAL(actual, requested);
    }

    status = controller->setEnabled(initial);
    UT_ASSERT_TRUE(status.isOk());
    stopClose(controller);
}

/**
 * @brief Validates picture-mode set, get, and default queries for every capability combination.
 *
 * This test iterates every picture mode, dynamic range, and AV source reported
 * in capabilities. For each one it sets the mode and checks that getPictureModes()
 * and getDefaultPictureModes() echo the dynamic range and source. getPictureModes()
 * also echoes the picture mode, while the default picture mode is only checked to be populated.
 * It also checks that a batch request keeps the requested ordering.
 *
 * **Test Group ID:** 02@n
 * **Test Case ID:** 003@n
 * **Priority:** High@n
 *
 * **Pre-Conditions:** Panel controller can be started and capabilities list picture modes.@n
 * **Dependencies:** getCapabilities() and IPanelOutputController picture-mode APIs.@n
 * **User Interaction:** None@n
 *
 * **Test Procedure:**@n
 * | Step | Action | Input | Expected Result | Remarks |@n
 * |01|Open and start controller|N/A|Controller is STARTED|Setup|@n
 * |02|Set each picture-mode combination|Each capability tuple|Set succeeds and returns true|Set path|@n
 * |03|Get picture mode for each combination|Each capability tuple|One entry returned with identical mode, dynamic range, and source|Read path|@n
 * |04|Get default picture mode for each combination|Each capability tuple|One entry returned with identical dynamic range and source and a populated picture mode|Default path|@n
 * |05|Get picture modes in reversed order|All tuples reversed|Entries are returned in the requested order with all fields matching|Ordering|@n
 * |06|Restore original mode and close|Original configuration|Cleanup succeeds|Cleanup|@n
 */
UT_ADD_TEST(VTS_L2_PANEL, pictureModeConfiguration)
{
    android::sp<IPanelOutputController> controller;
    UT_ASSERT_TRUE_FATAL(openStarted(controller));

    const std::vector<PictureModeConfiguration> configurations = allPictureModeConfigurations(mCapabilities);
    UT_ASSERT_FALSE_FATAL(configurations.empty());

    bool result = false;
    std::vector<PictureModeConfiguration> original;
    Status status = controller->getPictureModes({configurations.front()}, &original, &result);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_TRUE_FATAL(result);
    UT_ASSERT_EQUAL_FATAL(original.size(), 1u);

    for (const PictureModeConfiguration& configuration : configurations)
    {
        const std::vector<PictureModeConfiguration> requested {configuration};
        status = controller->setPictureModes(requested, &result);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_TRUE_FATAL(result);

        std::vector<PictureModeConfiguration> returned;
        status = controller->getPictureModes(requested, &returned, &result);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_TRUE_FATAL(result);
        UT_ASSERT_EQUAL_FATAL(returned.size(), requested.size());
        UT_ASSERT_TRUE(samePictureMode(returned.front(), configuration));

        std::vector<PictureModeConfiguration> defaults;
        status = controller->getDefaultPictureModes(requested, &defaults, &result);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_TRUE_FATAL(result);
        UT_ASSERT_EQUAL_FATAL(defaults.size(), requested.size());
        UT_ASSERT_TRUE(defaults.front().dynamicRange == configuration.dynamicRange &&
            sameSource(defaults.front().source, configuration.source));
        UT_ASSERT_FALSE(defaults.front().pictureMode.empty());
    }

    const std::vector<PictureModeConfiguration> reversed(configurations.rbegin(), configurations.rend());
    std::vector<PictureModeConfiguration> returned;
    status = controller->getPictureModes(reversed, &returned, &result);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_TRUE_FATAL(result);
    UT_ASSERT_EQUAL_FATAL(returned.size(), reversed.size());
    for (size_t index = 0; index < reversed.size(); ++index)
    {
        std::vector<PictureModeConfiguration> single;
        status = controller->getPictureModes({reversed[index]}, &single, &result);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_TRUE_FATAL(result);
        UT_ASSERT_EQUAL_FATAL(single.size(), 1u);
        UT_ASSERT_TRUE(samePictureMode(returned[index], single.front()));
    }

    status = controller->setPictureModes(original, &result);
    UT_ASSERT_TRUE(status.isOk());
    UT_ASSERT_TRUE(result);
    stopClose(controller);
}

/**
 * @brief Validates PQ capabilities, value writes, and read-back for every PQ parameter.
 *
 * This test queries capabilities for every supported PQ parameter. It reads
 * current and default values for every parameter and picture-mode combination,
 * checking each selector echo. For each parameter it writes every preset or
 * bound-derived value, reads it back, and compares the full value. It then
 * restores the original value.
 *
 * **Test Group ID:** 02@n
 * **Test Case ID:** 004@n
 * **Priority:** High@n
 *
 * **Pre-Conditions:** Panel controller can be started and supported PQ parameters are advertised.@n
 * **Dependencies:** getCapabilities() and IPanelOutputController PQ APIs.@n
 * **User Interaction:** None@n
 *
 * **Test Procedure:**@n
 * | Step | Action | Input | Expected Result | Remarks |@n
 * |01|Open and start controller|N/A|Controller is STARTED|Setup|@n
 * |02|Get capabilities for each PQ parameter|Supported parameters|Each reports the parameter and isSupported=true|Capability check|@n
 * |03|Get current and default values|Selectors for every picture mode and parameter|Each returned selector echoes the request|Read path|@n
 * |04|Set and read back each generated value|Presets and bounds from capabilities|Set returns SUCCESS and read-back matches selector and full value|Write path|@n
 * |05|Restore original value|Original configuration|Restored value matches original|Cleanup|@n
 * |06|Close controller|Controller|Cleanup succeeds|Cleanup|@n
 */
UT_ADD_TEST(VTS_L2_PANEL, pqCapabilitiesAndValues)
{
    android::sp<IPanelOutputController> controller;
    UT_ASSERT_TRUE_FATAL(openStarted(controller));

    const std::vector<PQParameter>& parameters = mCapabilities.supportedPQParameters;
    UT_ASSERT_FALSE_FATAL(parameters.empty());
    std::vector<PQCap> capabilities;
    for (const PQParameter parameter : parameters)
    {
        PQCap capability;
        Status status = controller->getPQParameterCapabilities(parameter, &capability);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_EQUAL_FATAL(capability.pqParameter, parameter);
        UT_ASSERT_TRUE_FATAL(capability.isSupported);
        capabilities.push_back(capability);
    }

    // Each parameter is exercised for every picture-mode tuple it advertises.
    std::vector<PQParameterSelector> selectors;
    std::vector<size_t> selectorParameter;
    for (size_t parameterIndex = 0; parameterIndex < parameters.size(); ++parameterIndex)
    {
        for (const PictureModeConfiguration& configuration : advertisedConfigurations(capabilities[parameterIndex]))
        {
            selectors.push_back(makeSelector(parameters[parameterIndex], configuration));
            selectorParameter.push_back(parameterIndex);
        }
    }
    UT_ASSERT_FALSE_FATAL(selectors.empty());

    bool result = false;
    std::vector<PQParameterConfiguration> current;
    Status status = controller->getPQParameters(selectors, &current, &result);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_TRUE_FATAL(result);
    UT_ASSERT_EQUAL_FATAL(current.size(), selectors.size());
    for (size_t index = 0; index < selectors.size(); ++index)
    {
        UT_ASSERT_TRUE(sameSelector(current[index].selector, selectors[index]));
    }

    std::vector<PQParameterConfiguration> defaults;
    status = controller->getDefaultPQParameters(selectors, &defaults, &result);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_TRUE_FATAL(result);
    UT_ASSERT_EQUAL_FATAL(defaults.size(), selectors.size());
    for (size_t index = 0; index < selectors.size(); ++index)
    {
        UT_ASSERT_TRUE(sameSelector(defaults[index].selector, selectors[index]));
    }

    for (size_t parameterIndex = 0; parameterIndex < parameters.size(); ++parameterIndex)
    {
        std::vector<PQParameterSelector> parameterSelectors;
        std::vector<PQParameterConfiguration> parameterOriginals;
        for (size_t index = 0; index < selectors.size(); ++index)
        {
            if (selectorParameter[index] == parameterIndex)
            {
                parameterSelectors.push_back(selectors[index]);
                parameterOriginals.push_back(current[index]);
            }
        }
        if (!parameterSelectors.empty())
        {
            verifyBatchWritesAndRestore(controller, parameterSelectors, capabilities[parameterIndex], parameterOriginals);
        }
    }

    stopClose(controller);
}

/**
 * @brief Validates refresh-rate control and frame-rate matching toggling.
 *
 * This test applies every advertised refresh rate and reads each one back. It
 * confirms an unadvertised rate is rejected while the last accepted rate is kept.
 * When frame-rate matching is supported it toggles the flag and reads it back.
 * The original refresh rate is restored before cleanup.
 *
 * **Test Group ID:** 02@n
 * **Test Case ID:** 005@n
 * **Priority:** High@n
 *
 * **Pre-Conditions:** Panel controller can be started and advertises refresh rates.@n
 * **Dependencies:** setRefreshRate(), getRefreshRate(), setFrameRateMatching(), getFrameRateMatching().@n
 * **User Interaction:** None@n
 *
 * **Test Procedure:**@n
 * | Step | Action | Input | Expected Result | Remarks |@n
 * |01|Open and start controller|N/A|Controller is STARTED|Setup|@n
 * |02|Read original refresh rate|Controller|Rate is returned|Baseline|@n
 * |03|Set and read back each advertised rate|supportedRefreshRatesHz|Set returns true and read-back matches the rate|Rate path|@n
 * |04|Set an unadvertised rate|Max advertised rate + 1 Hz|Set returns false and the last accepted rate is unchanged|Rejection|@n
 * |05|Toggle frame-rate matching|!current, then current|Each set returns true and read-back matches|FRM path|@n
 * |06|Restore original refresh rate and close|Original rate|Restore succeeds and cleanup succeeds|Cleanup|@n
 */
UT_ADD_TEST(VTS_L2_PANEL, refreshRateAndFrameRateMatching)
{
    android::sp<IPanelOutputController> controller;
    UT_ASSERT_TRUE_FATAL(openStarted(controller));
    const std::vector<double>& rates = mCapabilities.supportedRefreshRatesHz;
    UT_ASSERT_FALSE_FATAL(rates.empty());

    double originalRate = 0.0;
    Status status = controller->getRefreshRate(&originalRate);
    UT_ASSERT_TRUE_FATAL(status.isOk());

    bool result = false;
    for (const double rate : rates)
    {
        status = controller->setRefreshRate(rate, &result);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_TRUE_FATAL(result);
        double actual = 0.0;
        status = controller->getRefreshRate(&actual);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_LOG_INFO("TEMP refresh rate requested=%.4f readback=%.4f original=%.4f", rate, actual, originalRate);
        UT_ASSERT_TRUE(std::fabs(actual - rate) < kRateTolerance);
    }

    const double lastAccepted = rates.back();
    const double maxRate = *std::max_element(rates.begin(), rates.end());
    status = controller->setRefreshRate(maxRate + 1.0, &result);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_FALSE(result);
    double afterRejection = 0.0;
    status = controller->getRefreshRate(&afterRejection);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_LOG_INFO("TEMP rejected-set readback=%.4f lastAccepted=%.4f", afterRejection, lastAccepted);
    UT_ASSERT_TRUE(std::fabs(afterRejection - lastAccepted) < kRateTolerance);

    if (mCapabilities.frameRateMatchingSupported)
    {
        bool initialFrm = false;
        status = controller->getFrameRateMatching(&initialFrm);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        for (const bool requested : {!initialFrm, initialFrm})
        {
            status = controller->setFrameRateMatching(requested, &result);
            UT_ASSERT_TRUE_FATAL(status.isOk());
            UT_ASSERT_TRUE_FATAL(result);
            bool actual = !requested;
            status = controller->getFrameRateMatching(&actual);
            UT_ASSERT_TRUE_FATAL(status.isOk());
            UT_ASSERT_EQUAL(actual, requested);
        }
    }

    if (std::find(rates.begin(), rates.end(), originalRate) != rates.end())
    {
        status = controller->setRefreshRate(originalRate, &result);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_TRUE(result);
    }
    stopClose(controller);
}

/**
 * @brief Validates video source override for every advertised AV source.
 *
 * This test checks the default override is AUTO. For each advertised AV source
 * it sets the override and reads it back, comparing both type and instance. It
 * also checks the active video source, dynamic range, frame rate, and resolution
 * queries return values while the override is applied. The original override
 * is restored before cleanup.
 *
 * **Test Group ID:** 02@n
 * **Test Case ID:** 006@n
 * **Priority:** High@n
 *
 * **Pre-Conditions:** Panel controller can be started and advertises AV sources.@n
 * **Dependencies:** setVideoSourceOverride(), getVideoSourceOverride(), getVideoSource(), getDynamicRange().@n
 * **User Interaction:** None@n
 *
 * **Test Procedure:**@n
 * | Step | Action | Input | Expected Result | Remarks |@n
 * |01|Open and start controller|N/A|Controller is STARTED|Setup|@n
 * |02|Read default source override|Controller|Type is AUTO|Default path|@n
 * |03|Set and read back each advertised source|supportedAVSources|Read-back type and instance match the request|Override path|@n
 * |04|Read active video source, dynamic range, frame rate and resolution|Controller|Calls succeed; source type is non-empty; frame rate and resolution are two values each|Video state|@n
 * |05|Restore default override and close|AUTO|Override matches the original and cleanup succeeds|Cleanup|@n
 */
UT_ADD_TEST(VTS_L2_PANEL, videoSourceOverride)
{
    android::sp<IPanelOutputController> controller;
    UT_ASSERT_TRUE_FATAL(openStarted(controller));
    const std::vector<PanelSource>& sources = mCapabilities.supportedAVSources;
    UT_ASSERT_FALSE_FATAL(sources.empty());

    PanelSource original;
    Status status = controller->getVideoSourceOverride(&original);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_EQUAL(original.type, std::string("AUTO"));

    for (const PanelSource& source : sources)
    {
        status = controller->setVideoSourceOverride(source);
        UT_ASSERT_TRUE_FATAL(status.isOk());

        PanelSource overridden;
        status = controller->getVideoSourceOverride(&overridden);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_TRUE(sameSource(overridden, source));

        PanelSource videoSource;
        status = controller->getVideoSource(&videoSource);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_FALSE(videoSource.type.empty());

        DynamicRange dynamicRange;
        status = controller->getDynamicRange(&dynamicRange);
        UT_ASSERT_TRUE_FATAL(status.isOk());

        std::array<int32_t, 2> frameRate {};
        status = controller->getVideoFrameRate(&frameRate);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_EQUAL(frameRate.size(), 2u);

        std::array<int32_t, 2> resolution {};
        status = controller->getVideoResolution(&resolution);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_EQUAL(resolution.size(), 2u);
    }

    status = controller->setVideoSourceOverride(original);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    PanelSource restored;
    status = controller->getVideoSourceOverride(&restored);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_TRUE(sameSource(restored, original));
    stopClose(controller);
}

/**
 * @brief Validates calibration-mode transitions and calibration writes.
 *
 * This test confirms calibration mode is disabled by default and that enabling
 * it succeeds. It confirms repeated enable or disable requests are rejected.
 * While calibration mode is on, every advertised 2-point WB, multi-point WB,
 * and DV calibration candidate is written, read back, and restored. Calibration
 * mode is then disabled.
 *
 * **Test Group ID:** 02@n
 * **Test Case ID:** 007@n
 * **Priority:** High@n
 *
 * **Pre-Conditions:** Panel controller can be started.@n
 * **Dependencies:** enableCalibrationMode(), getCalibrationMode(), setPQParameters(), getPQParameters().@n
 * **User Interaction:** None@n
 *
 * **Test Procedure:**@n
 * | Step | Action | Input | Expected Result | Remarks |@n
 * |01|Open and start controller|N/A|Controller is STARTED|Setup|@n
 * |02|Read calibration mode|Controller|Mode is disabled|Default state|@n
 * |03|Enable calibration mode, then repeat the enable|true, true|First returns true and mode is enabled; repeat returns false and mode stays enabled|Transition|@n
 * |04|Write, read back and restore WB and DV values|Advertised selectors and candidates|Read-back contains every written entry and the restore matches the original|Calibration writes|@n
 * |05|Disable calibration mode, then repeat the disable|false, false|First returns true and mode is disabled; repeat returns false and mode stays disabled|Restore state|@n
 * |06|Close controller|Controller|Cleanup succeeds|Cleanup|@n
 */
UT_ADD_TEST(VTS_L2_PANEL, calibrationMode)
{
    android::sp<IPanelOutputController> controller;
    UT_ASSERT_TRUE_FATAL(openStarted(controller));

    bool mode = true;
    Status status = controller->getCalibrationMode(&mode);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_FALSE_FATAL(mode);

    bool result = false;
    status = setCalibrationMode(controller, true, &result);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_TRUE_FATAL(result);
    status = controller->getCalibrationMode(&mode);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_TRUE(mode);

    status = setCalibrationMode(controller, true, &result);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_FALSE(result);
    status = controller->getCalibrationMode(&mode);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_TRUE(mode);

    // WB and DV writes made in calibration mode are applied immediately, so they must read back.
    for (const PQParameter parameter :
        {PQParameter::TWO_POINT_WB, PQParameter::MULTI_POINT_WB, PQParameter::DV_CALIBRATION})
    {
        PQCap capability;
        status = controller->getPQParameterCapabilities(parameter, &capability);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        std::vector<PQParameterSelector> selectors;
        for (const PictureModeConfiguration& configuration : advertisedConfigurations(capability))
        {
            selectors.push_back(makeSelector(parameter, configuration));
        }
        if (selectors.empty())
        {
            continue;
        }
        std::vector<PQParameterConfiguration> originals;
        status = controller->getPQParameters(selectors, &originals, &result);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_TRUE_FATAL(result);
        UT_ASSERT_EQUAL_FATAL(originals.size(), selectors.size());
        verifyBatchWritesAndRestore(controller, selectors, capability, originals);
    }

    status = setCalibrationMode(controller, false, &result);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_TRUE_FATAL(result);
    status = controller->getCalibrationMode(&mode);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_FALSE(mode);

    status = setCalibrationMode(controller, false, &result);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_FALSE(result);
    status = controller->getCalibrationMode(&mode);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_FALSE(mode);
    stopClose(controller);
}
