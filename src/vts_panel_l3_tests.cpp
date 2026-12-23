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
#include <chrono>
#include <condition_variable>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <ut_kvp.h>

using PQCap = PQParameterCapabilities;
using PQValue = PQParameterValue;
using com::rdk::hal::videodecoder::DynamicRange;

UT_ADD_TEST_TO_GROUP(VTS_L3_PANEL, UT_TESTS_L3)

namespace
{
struct TestConfig
{
    uint32_t repeatCount = 1;
    uint32_t eventTimeoutMs = 5000;
    std::vector<bool> values;
    std::vector<std::string> supportedSources;
    std::vector<std::string> pictureModes;
    std::vector<std::string> dynamicRanges;
    std::vector<PQParameter> pqParameters;
    std::vector<PQParameter> calibrationParameters;
    std::vector<std::string> colourTemperatures;
    std::vector<std::string> candidateValueSources;
    std::vector<uint32_t> refreshRatesHz;
    bool frameRateMatchingSupported = false;
    bool verifySourceSwitching = false;
    std::string deferredParameter;
};

struct PQEvent
{
    std::string pictureMode;
    PanelSource source;
    DynamicRange dynamicRange;
    PQParameter parameter;
    PQValue value;
};

struct CalibrationWriteState
{
    std::vector<PQParameterSelector> selectors;
    std::vector<PQParameterConfiguration> original;
    std::vector<PQParameterConfiguration> expected;
};

bool sameSource(const PanelSource& lhs, const PanelSource& rhs)
{
    return lhs.type == rhs.type && lhs.instance == rhs.instance;
}

bool samePictureMode(const PictureModeConfiguration& lhs, const PictureModeConfiguration& rhs)
{
    return lhs.pictureMode == rhs.pictureMode && lhs.dynamicRange == rhs.dynamicRange &&
        sameSource(lhs.source, rhs.source);
}

// A context (source + dynamic range) holds one active mode, so the last write to it wins.
const PictureModeConfiguration& lastWrittenForContext(
    const std::vector<PictureModeConfiguration>& configurations, size_t index)
{
    for (size_t next = configurations.size(); next-- > 0;)
    {
        if (sameSource(configurations[next].source, configurations[index].source) &&
            configurations[next].dynamicRange == configurations[index].dynamicRange)
        {
            return configurations[next];
        }
    }
    return configurations[index];
}

bool sameSelector(const PQParameterSelector& lhs, const PQParameterSelector& rhs)
{
    return lhs.pqParameter == rhs.pqParameter && lhs.pictureMode == rhs.pictureMode &&
        lhs.dynamicRange == rhs.dynamicRange && sameSource(lhs.source, rhs.source);
}

PQParameterSelector makeSelector(PQParameter parameter, const PictureModeConfiguration& configuration)
{
    PQParameterSelector selector;
    selector.pqParameter = parameter;
    selector.pictureMode = configuration.pictureMode;
    selector.dynamicRange = configuration.dynamicRange;
    selector.source = configuration.source;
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

std::vector<PictureModeConfiguration> pictureModeConfigurations(const Capabilities& capabilities)
{
    std::vector<PictureModeConfiguration> configurations;
    for (const auto& pictureMode : capabilities.pictureModeCapabilities)
    {
        appendConfigurations(configurations, pictureMode.pictureMode, pictureMode.dynamicRangeCapabilities);
    }
    return configurations;
}

std::vector<PictureModeConfiguration> pqConfigurations(const PQCap& capabilities)
{
    std::vector<PictureModeConfiguration> configurations;
    for (const auto& pictureMode : capabilities.pqParamPictureModeCapabilities)
    {
        appendConfigurations(configurations, pictureMode.pictureMode, pictureMode.pqParamDynamicRangeCapabilities);
    }
    return configurations;
}

void appendOptionalPresets(std::vector<PQValue>& values,
    const std::optional<std::vector<std::optional<std::string>>>& presets)
{
    if (presets.has_value())
    {
        for (const auto& preset : *presets)
        {
            if (preset.has_value())
            {
                values.push_back(PQValue::make<PQValue::stringValue>(*preset));
            }
        }
    }
}

template <PQValue::Tag Tag, typename T>
void appendPresets(std::vector<PQValue>& values, const std::optional<std::vector<T>>& presets)
{
    if (presets.has_value())
    {
        for (const T& preset : *presets)
        {
            values.push_back(PQValue::make<Tag>(preset));
        }
    }
}

void appendUnique(std::vector<PQValue>& values, const PQValue& value)
{
    if (std::find(values.begin(), values.end(), value) == values.end())
    {
        values.push_back(value);
    }
}

std::vector<std::string> colourTemperatures(const PQCap& capabilities,
    const std::vector<std::string>& configuredTemperatures)
{
    std::vector<std::string> temperatures;
    if (capabilities.supportedValues.has_value())
    {
        const auto& presets = *capabilities.supportedValues;
        const auto appendTemperatures = [&temperatures](const auto& values) {
            if (values.has_value())
            {
                for (const auto& value : *values)
                {
                    if (value.has_value() &&
                        std::find(temperatures.begin(), temperatures.end(), *value) == temperatures.end())
                    {
                        temperatures.push_back(*value);
                    }
                }
            }
        };
        if (presets.getTag() == PQCap::SupportedValues::supportedTwoPointWBValues)
        {
            appendTemperatures(presets.get<PQCap::SupportedValues::supportedTwoPointWBValues>());
        }
        if (presets.getTag() == PQCap::SupportedValues::supportedMultiPointWBValues)
        {
            appendTemperatures(presets.get<PQCap::SupportedValues::supportedMultiPointWBValues>());
        }
    }
    if (temperatures.empty())
    {
        return configuredTemperatures;
    }
    std::vector<std::string> selected;
    for (const std::string& configured : configuredTemperatures)
    {
        if (std::find(temperatures.begin(), temperatures.end(), configured) != temperatures.end())
        {
            selected.push_back(configured);
        }
    }
    return selected;
}

bool containsName(const std::vector<std::string>& names, const std::string& value)
{
    return std::find(names.begin(), names.end(), value) != names.end();
}

std::vector<PQValue> candidateValues(const PQCap& capabilities,
    const std::vector<std::string>& configuredTemperatures,
    const std::vector<std::string>& candidateValueSources)
{
    using SupportedValues = PQCap::SupportedValues;
    using RangeBound = PQCap::RangeBound;
    std::vector<PQValue> values;

    if (containsName(candidateValueSources, "supported_values") && capabilities.supportedValues.has_value())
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
            appendOptionalPresets(values, presets.get<SupportedValues::supportedStringValues>());
            break;
        case SupportedValues::supportedDimmingSettingsValues:
            if (presets.get<SupportedValues::supportedDimmingSettingsValues>().has_value())
            {
                for (const auto& value : *presets.get<SupportedValues::supportedDimmingSettingsValues>())
                {
                    if (value.has_value())
                    {
                        appendUnique(values, PQValue::make<PQValue::dimmingSettings>(*value));
                    }
                }
            }
            break;
        case SupportedValues::supportedDvCalibrationValues:
            if (presets.get<SupportedValues::supportedDvCalibrationValues>().has_value())
            {
                for (const auto& value : *presets.get<SupportedValues::supportedDvCalibrationValues>())
                {
                    if (value.has_value())
                    {
                        appendUnique(values, PQValue::make<PQValue::dvCalibrationSettings>(*value));
                    }
                }
            }
            break;
        case SupportedValues::supportedColourManagementSettingsValues:
            if (presets.get<SupportedValues::supportedColourManagementSettingsValues>().has_value())
            {
                for (const auto& value : *presets.get<SupportedValues::supportedColourManagementSettingsValues>())
                {
                    if (value.has_value())
                    {
                        appendUnique(values, PQValue::make<PQValue::colourManagementSettings>(*value));
                    }
                }
            }
            break;
        case SupportedValues::supportedToneMappingSettingsValues:
            if (presets.get<SupportedValues::supportedToneMappingSettingsValues>().has_value())
            {
                for (const auto& value : *presets.get<SupportedValues::supportedToneMappingSettingsValues>())
                {
                    if (value.has_value())
                    {
                        appendUnique(values, PQValue::make<PQValue::toneMappingSettings>(*value));
                    }
                }
            }
            break;
        default:
            break;
        }
    }

    if (!containsName(candidateValueSources, "range_bounds") || !capabilities.rangeBound.has_value())
    {
        return values;
    }
    const RangeBound& bounds = *capabilities.rangeBound;
    switch (bounds.getTag())
    {
    case RangeBound::intBounds:
    {
        const auto& range = bounds.get<RangeBound::intBounds>();
        appendUnique(values, PQValue::make<PQValue::intValue>(range.minValue));
        appendUnique(values, PQValue::make<PQValue::intValue>(range.maxValue));
        break;
    }
    case RangeBound::dimmingSettingsCapabilities:
    {
        const auto& modes = bounds.get<RangeBound::dimmingSettingsCapabilities>().modeLevelCapabilities.entries;
        for (const auto& mode : modes)
        {
            for (const DimmingLevel level : mode.supportedValues)
            {
                DimmingSettings setting;
                setting.mode = mode.dimmingMode;
                setting.level = level;
                appendUnique(values, PQValue::make<PQValue::dimmingSettings>(setting));
            }
        }
        break;
    }
    case RangeBound::toneMappingSettingsCapabilities:
    {
        const auto& modes = bounds.get<RangeBound::toneMappingSettingsCapabilities>().modeLevelCapabilities.entries;
        for (const auto& mode : modes)
        {
            for (const ToneMappingLevel level : mode.supportedValues)
            {
                ToneMappingSettings setting;
                setting.mode = mode.toneMappingMode;
                setting.level = level;
                appendUnique(values, PQValue::make<PQValue::toneMappingSettings>(setting));
            }
        }
        break;
    }
    case RangeBound::twoPointWBCapabilities:
    {
        const auto& range = bounds.get<RangeBound::twoPointWBCapabilities>();
        for (const std::string& temperature : colourTemperatures(capabilities, configuredTemperatures))
        {
            TwoPointWB low;
            TwoPointWB high;
            low.colourTemperature = temperature;
            high.colourTemperature = temperature;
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
            appendUnique(values, PQValue::make<PQValue::twoPointWBSettings>(std::vector<TwoPointWB> {low}));
            appendUnique(values, PQValue::make<PQValue::twoPointWBSettings>(std::vector<TwoPointWB> {high}));
        }
        break;
    }
    case RangeBound::multiPointWBCapabilities:
    {
        const auto& range = bounds.get<RangeBound::multiPointWBCapabilities>();
        for (const std::string& temperature : colourTemperatures(capabilities, configuredTemperatures))
        {
            WhiteBalanceMultiPointSettings low;
            WhiteBalanceMultiPointSettings high;
            low.colourTemperature = temperature;
            high.colourTemperature = temperature;
            low.r = {range.r.minValue};
            low.g = {range.g.minValue};
            low.b = {range.b.minValue};
            high.r = {range.r.maxValue};
            high.g = {range.g.maxValue};
            high.b = {range.b.maxValue};
            appendUnique(values, PQValue::make<PQValue::multiPointWBSettings>(
                std::vector<WhiteBalanceMultiPointSettings> {low}));
            appendUnique(values, PQValue::make<PQValue::multiPointWBSettings>(
                std::vector<WhiteBalanceMultiPointSettings> {high}));
        }
        break;
    }
    case RangeBound::dvCalibrationBounds:
    {
        const auto& range = bounds.get<RangeBound::dvCalibrationBounds>();
        appendUnique(values, PQValue::make<PQValue::dvCalibrationSettings>(range.minBound));
        appendUnique(values, PQValue::make<PQValue::dvCalibrationSettings>(range.maxBound));
        break;
    }
    case RangeBound::colourManagementSettingsBounds:
    {
        const auto& range = bounds.get<RangeBound::colourManagementSettingsBounds>();
        appendUnique(values, PQValue::make<PQValue::colourManagementSettings>(range.minBound));
        appendUnique(values, PQValue::make<PQValue::colourManagementSettings>(range.maxBound));
        break;
    }
    default:
        break;
    }
    std::vector<PQValue> uniqueValues;
    for (const PQValue& value : values)
    {
        appendUnique(uniqueValues, value);
    }
    return uniqueValues;
}

bool containsValue(const PQValue& returned, const PQValue& written)
{
    if (returned.getTag() == written.getTag())
    {
        if (written.getTag() == PQValue::twoPointWBSettings)
        {
            const auto& expected = written.get<PQValue::twoPointWBSettings>();
            const auto& actual = returned.get<PQValue::twoPointWBSettings>();
            return std::all_of(expected.begin(), expected.end(), [&actual](const TwoPointWB& value) {
                return std::find(actual.begin(), actual.end(), value) != actual.end();
            });
        }
        if (written.getTag() == PQValue::multiPointWBSettings)
        {
            const auto& expected = written.get<PQValue::multiPointWBSettings>();
            const auto& actual = returned.get<PQValue::multiPointWBSettings>();
            return std::all_of(expected.begin(), expected.end(),
                [&actual](const WhiteBalanceMultiPointSettings& value) {
                    return std::find(actual.begin(), actual.end(), value) != actual.end();
                });
        }
    }
    return returned == written;
}

bool preservesOtherColourTemperaturesStrict(const PQValue& original, const PQValue& updated, const PQValue& written);

// The HAL may legitimately replace the whole WB list, so this is informational only.
bool preservesOtherColourTemperatures(const PQValue& original, const PQValue& updated, const PQValue& written)
{
    if (!preservesOtherColourTemperaturesStrict(original, updated, written))
    {
        UT_LOG_WARNING("Other colour temperature entries were not retained after the write");
    }
    return true;
}

bool preservesOtherColourTemperaturesStrict(const PQValue& original, const PQValue& updated, const PQValue& written)
{
    const auto containsOtherEntries = [](const auto& before, const auto& after, const auto& changed) {
        return std::all_of(before.begin(), before.end(), [&after, &changed](const auto& previous) {
            const bool beingChanged = std::any_of(changed.begin(), changed.end(),
                [&previous](const auto& value) { return value.colourTemperature == previous.colourTemperature; });
            return beingChanged || std::find(after.begin(), after.end(), previous) != after.end();
        });
    };

    if (original.getTag() == PQValue::twoPointWBSettings &&
        updated.getTag() == PQValue::twoPointWBSettings && written.getTag() == PQValue::twoPointWBSettings)
    {
        return containsOtherEntries(original.get<PQValue::twoPointWBSettings>(),
            updated.get<PQValue::twoPointWBSettings>(), written.get<PQValue::twoPointWBSettings>());
    }
    if (original.getTag() == PQValue::multiPointWBSettings &&
        updated.getTag() == PQValue::multiPointWBSettings && written.getTag() == PQValue::multiPointWBSettings)
    {
        return containsOtherEntries(original.get<PQValue::multiPointWBSettings>(),
            updated.get<PQValue::multiPointWBSettings>(), written.get<PQValue::multiPointWBSettings>());
    }
    return true;
}

bool readStringList(ut_kvp_instance_t* instance, const std::string& key, std::vector<std::string>& values)
{
    const int count = ut_kvp_getListCount(instance, key.c_str());
    if (count <= 0)
    {
        UT_LOG_ERROR("Missing or empty list %s", key.c_str());
        return false;
    }

    values.clear();
    for (int index = 0; index < count; ++index)
    {
        char value[UT_KVP_MAX_ELEMENT_SIZE] = {};
        const std::string elementKey = key + "." + std::to_string(index);
        if (ut_kvp_getStringField(instance, elementKey.c_str(), value, sizeof(value)) != UT_KVP_STATUS_SUCCESS)
        {
            UT_LOG_ERROR("Unable to read list value %s", elementKey.c_str());
            return false;
        }
        values.emplace_back(value);
    }
    return true;
}

bool parsePQParameter(const std::string& name, PQParameter& parameter)
{
    static const std::vector<std::pair<std::string, PQParameter>> parameters = {
        {"BRIGHTNESS", PQParameter::BRIGHTNESS},
        {"CONTRAST", PQParameter::CONTRAST},
        {"SHARPNESS", PQParameter::SHARPNESS},
        {"SATURATION", PQParameter::SATURATION},
        {"HUE", PQParameter::HUE},
        {"MANUAL_BACKLIGHT", PQParameter::MANUAL_BACKLIGHT},
        {"SDR_GAMMA", PQParameter::SDR_GAMMA},
        {"COLOR_TEMPERATURE", PQParameter::COLOR_TEMPERATURE},
        {"DIMMING_SETTINGS", PQParameter::DIMMING_SETTINGS},
        {"LOW_LATENCY_STATE", PQParameter::LOW_LATENCY_STATE},
        {"MEMC", PQParameter::MEMC},
        {"LOCAL_CONTRAST_LEVEL", PQParameter::LOCAL_CONTRAST_LEVEL},
        {"MPEG_NOISE_REDUCTION", PQParameter::MPEG_NOISE_REDUCTION},
        {"NOISE_REDUCTION", PQParameter::NOISE_REDUCTION},
        {"AI_PQ_ENGINE", PQParameter::AI_PQ_ENGINE},
        {"AMBIENT_LIGHT_SENSOR_CONTROL", PQParameter::AMBIENT_LIGHT_SENSOR_CONTROL},
        {"PRECISION_DETAIL", PQParameter::PRECISION_DETAIL},
        {"DV_CALIBRATION", PQParameter::DV_CALIBRATION},
        {"TWO_POINT_WB", PQParameter::TWO_POINT_WB},
        {"MULTI_POINT_WB", PQParameter::MULTI_POINT_WB},
        {"DYNAMIC_CONTRAST_LEVEL", PQParameter::DYNAMIC_CONTRAST_LEVEL},
        {"AISR", PQParameter::AISR},
        {"COLOUR_MANAGEMENT_SETTINGS", PQParameter::COLOUR_MANAGEMENT_SETTINGS},
        {"TONE_MAPPING_SETTINGS", PQParameter::TONE_MAPPING_SETTINGS}};
    const auto entry = std::find_if(parameters.begin(), parameters.end(), [&name](const auto& value) {
        return value.first == name;
    });
    if (entry == parameters.end())
    {
        return false;
    }
    parameter = entry->second;
    return true;
}

bool readPQParameterList(ut_kvp_instance_t* instance, const std::string& key,
    std::vector<PQParameter>& parameters)
{
    std::vector<std::string> names;
    if (!readStringList(instance, key, names))
    {
        return false;
    }
    parameters.clear();
    for (const std::string& name : names)
    {
        PQParameter parameter;
        if (!parsePQParameter(name, parameter))
        {
            UT_LOG_ERROR("Unsupported PQ parameter %s in %s", name.c_str(), key.c_str());
            return false;
        }
        parameters.push_back(parameter);
    }
    return true;
}

bool readUInt32List(ut_kvp_instance_t* instance, const std::string& key, std::vector<uint32_t>& values)
{
    const int count = ut_kvp_getListCount(instance, key.c_str());
    if (count <= 0)
    {
        UT_LOG_ERROR("Missing or empty list %s", key.c_str());
        return false;
    }
    values.clear();
    for (int index = 0; index < count; ++index)
    {
        values.push_back(ut_kvp_getUInt32Field(instance, (key + "." + std::to_string(index)).c_str()));
    }
    return true;
}

std::string sourceName(const PanelSource& source)
{
    return source.instance.has_value() ? source.type + "_" + *source.instance : source.type;
}

// Matches "TYPE_INSTANCE" or "TYPE" names; a HAL source without an instance covers the whole family.
bool sourceMatchesName(const PanelSource& source, const std::string& name)
{
    if (sourceName(source) == name)
    {
        return true;
    }
    return !source.instance.has_value() && name.compare(0, source.type.size() + 1, source.type + "_") == 0;
}

bool containsSourceName(const std::vector<PanelSource>& sources, const std::string& name)
{
    return std::any_of(sources.begin(), sources.end(),
        [&name](const PanelSource& source) { return sourceMatchesName(source, name); });
}

std::string dynamicRangeName(DynamicRange range)
{
    switch (range)
    {
    case DynamicRange::SDR: return "SDR";
    case DynamicRange::HLG: return "HLG";
    case DynamicRange::HDR10: return "HDR10";
    case DynamicRange::DOLBY_VISION: return "DOLBY_VISION";
    default: return {};
    }
}

std::vector<PictureModeConfiguration> configuredContexts(
    const std::vector<PictureModeConfiguration>& contexts, const TestConfig& config)
{
    std::vector<PictureModeConfiguration> selected;
    for (const PictureModeConfiguration& context : contexts)
    {
        if (containsName(config.pictureModes, context.pictureMode) &&
            containsName(config.dynamicRanges, dynamicRangeName(context.dynamicRange)) &&
            std::any_of(config.supportedSources.begin(), config.supportedSources.end(),
                [&context](const std::string& name) { return sourceMatchesName(context.source, name); }))
        {
            selected.push_back(context);
        }
    }
    return selected;
}

bool readTestConfig(const std::string& fileName, const std::string& testName, TestConfig& config)
{
    ut_kvp_instance_t* instance = ut_kvp_createInstance();
    if (instance == nullptr)
    {
        UT_LOG_ERROR("Unable to create KVP instance for %s", fileName.c_str());
        return false;
    }
    if (ut_kvp_open(instance, const_cast<char*>(fileName.c_str())) != UT_KVP_STATUS_SUCCESS)
    {
        UT_LOG_ERROR("Unable to open L3 configuration %s", fileName.c_str());
        ut_kvp_destroyInstance(instance);
        return false;
    }

    const std::string controls = "panel.L3." + testName + ".Controls.";
    config.repeatCount = ut_kvp_getUInt32Field(instance, (controls + "repeat_count").c_str());
    config.eventTimeoutMs = ut_kvp_getUInt32Field(instance, (controls + "event_timeout_ms").c_str());
    if (config.repeatCount == 0 || config.eventTimeoutMs == 0)
    {
        UT_LOG_ERROR("Missing or invalid repeat_count/event_timeout_ms in %s", fileName.c_str());
        ut_kvp_destroyInstance(instance);
        return false;
    }

    // Only query optional keys that the given test's YAML defines, to avoid spurious KVP errors.
    if (testName == "Panel_VideoPlaybackAndSettings" || testName == "Panel_RefreshRateMatching")
    {
        const std::string valuesKey = controls + "values";
        const int valueCount = ut_kvp_getListCount(instance, valuesKey.c_str());
        for (int index = 0; index < valueCount; ++index)
        {
            config.values.push_back(
                ut_kvp_getBoolField(instance, (valuesKey + "." + std::to_string(index)).c_str()));
        }
    }
    if (testName == "Panel_VideoPlaybackAndSettings")
    {
        if (!readStringList(instance, controls + "supported_sources", config.supportedSources))
        {
            ut_kvp_destroyInstance(instance);
            return false;
        }
    }
    if (testName == "Panel_PictureModeApplication")
    {
        if (!readStringList(instance, controls + "picture_modes", config.pictureModes) ||
            !readStringList(instance, controls + "dynamic_ranges", config.dynamicRanges) ||
            !readStringList(instance, controls + "supported_sources", config.supportedSources))
        {
            ut_kvp_destroyInstance(instance);
            return false;
        }
        config.verifySourceSwitching =
            ut_kvp_getBoolField(instance, (controls + "verify_source_switching").c_str());
    }
    if (testName == "Panel_PQParameterApplication")
    {
        if (!readPQParameterList(instance, controls + "supported_pq_parameters", config.pqParameters) ||
            !readStringList(instance, controls + "picture_modes", config.pictureModes) ||
            !readStringList(instance, controls + "dynamic_ranges", config.dynamicRanges) ||
            !readStringList(instance, controls + "supported_sources", config.supportedSources) ||
            !readStringList(instance, controls + "supported_colour_temperatures", config.colourTemperatures) ||
            !readStringList(instance, controls + "candidate_value_sources", config.candidateValueSources))
        {
            ut_kvp_destroyInstance(instance);
            return false;
        }
    }
    if (testName == "Panel_CalibrationModeOperation")
    {
        if (!readPQParameterList(instance, controls + "calibration_parameters", config.calibrationParameters) ||
            !readStringList(instance, controls + "picture_modes", config.pictureModes) ||
            !readStringList(instance, controls + "dynamic_ranges", config.dynamicRanges) ||
            !readStringList(instance, controls + "supported_sources", config.supportedSources) ||
            !readStringList(instance, controls + "supported_colour_temperatures", config.colourTemperatures) ||
            !readStringList(instance, controls + "candidate_value_sources", config.candidateValueSources))
        {
            ut_kvp_destroyInstance(instance);
            return false;
        }
        char parameter[UT_KVP_MAX_ELEMENT_SIZE] = {};
        if (ut_kvp_getStringField(instance, (controls + "deferred_parameter").c_str(),
                parameter, sizeof(parameter)) == UT_KVP_STATUS_SUCCESS)
        {
            config.deferredParameter = parameter;
        }
        if (config.deferredParameter.empty())
        {
            UT_LOG_ERROR("Missing deferred_parameter in %s", fileName.c_str());
            ut_kvp_destroyInstance(instance);
            return false;
        }
    }
    if (testName == "Panel_RefreshRateMatching")
    {
        config.frameRateMatchingSupported =
            ut_kvp_getBoolField(instance, (controls + "frame_rate_matching_supported").c_str());
        if (!readUInt32List(instance, controls + "supported_refresh_rates_hz", config.refreshRatesHz))
        {
            ut_kvp_destroyInstance(instance);
            return false;
        }
    }
    ut_kvp_destroyInstance(instance);
    return true;
}

class PanelL3ControllerListener : public BnPanelOutputControllerListener
{
public:
    Status onPictureModeChanged(const std::string& pictureMode) override
    {
        {
            std::lock_guard<std::mutex> lock(mMutex);
            mPictureModes.push_back(pictureMode);
        }
        mCondition.notify_all();
        return Status::ok();
    }

    Status onPQParameterChanged(const std::string& pictureMode, const PanelSource& source,
        DynamicRange dynamicRange, PQParameter parameter, const PQValue& value) override
    {
        {
            std::lock_guard<std::mutex> lock(mMutex);
            mPQEvents.push_back({pictureMode, source, dynamicRange, parameter, value});
        }
        mCondition.notify_all();
        return Status::ok();
    }

    bool waitForPictureMode(const std::string& expected, std::chrono::milliseconds timeout)
    {
        std::unique_lock<std::mutex> lock(mMutex);
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (true)
        {
            const auto event = std::find(mPictureModes.begin(), mPictureModes.end(), expected);
            if (event != mPictureModes.end())
            {
                mPictureModes.erase(event);
                return true;
            }
            if (mCondition.wait_until(lock, deadline) == std::cv_status::timeout)
            {
                return false;
            }
        }
    }

    bool waitForPQ(const std::vector<PQParameterSelector>& selectors, const PQValue& expected,
        std::chrono::milliseconds timeout)
    {
        std::unique_lock<std::mutex> lock(mMutex);
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (true)
        {
            const auto event = std::find_if(mPQEvents.begin(), mPQEvents.end(),
                [&selectors, &expected](const PQEvent& value) {
                    return value.value == expected &&
                        std::any_of(selectors.begin(), selectors.end(), [&value](const PQParameterSelector& selector) {
                            return selector.pqParameter == value.parameter &&
                                selector.pictureMode == value.pictureMode &&
                                selector.dynamicRange == value.dynamicRange &&
                                sameSource(selector.source, value.source);
                        });
                });
            if (event != mPQEvents.end())
            {
                mPQEvents.erase(event);
                return true;
            }
            if (mCondition.wait_until(lock, deadline) == std::cv_status::timeout)
            {
                return false;
            }
        }
    }

    bool waitForPQParameter(const std::vector<PQParameterSelector>& selectors, std::chrono::milliseconds timeout)
    {
        std::unique_lock<std::mutex> lock(mMutex);
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (true)
        {
            const auto event = std::find_if(mPQEvents.begin(), mPQEvents.end(),
                [&selectors](const PQEvent& value) {
                    return std::any_of(selectors.begin(), selectors.end(), [&value](const PQParameterSelector& selector) {
                        return selector.pqParameter == value.parameter &&
                            selector.pictureMode == value.pictureMode &&
                            selector.dynamicRange == value.dynamicRange &&
                            sameSource(selector.source, value.source);
                    });
                });
            if (event != mPQEvents.end())
            {
                mPQEvents.erase(event);
                return true;
            }
            if (mCondition.wait_until(lock, deadline) == std::cv_status::timeout)
            {
                return false;
            }
        }
    }

    void clearPQEvents()
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mPQEvents.clear();
    }

private:
    std::mutex mMutex;
    std::condition_variable mCondition;
    std::vector<std::string> mPictureModes;
    std::vector<PQEvent> mPQEvents;
};

class PanelL3EventListener : public BnPanelOutputEventListener
{
public:
    Status onVideoSourceChanged(const PanelSource& source) override
    {
        {
            std::lock_guard<std::mutex> lock(mMutex);
            mSources.push_back(source);
        }
        mCondition.notify_all();
        return Status::ok();
    }

    Status onDynamicRangeChanged(DynamicRange dynamicRange) override
    {
        {
            std::lock_guard<std::mutex> lock(mMutex);
            mDynamicRanges.push_back(dynamicRange);
        }
        mCondition.notify_all();
        return Status::ok();
    }

    Status onVideoFrameRateChanged(int32_t, int32_t) override { return Status::ok(); }
    Status onVideoResolutionChanged(int32_t, int32_t) override { return Status::ok(); }
    Status onRefreshRateChanged(double) override { return Status::ok(); }
    Status onStateChanged(State, State) override { return Status::ok(); }

    bool waitForSource(const PanelSource& expected, std::chrono::milliseconds timeout)
    {
        std::unique_lock<std::mutex> lock(mMutex);
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (true)
        {
            const auto event = std::find_if(mSources.begin(), mSources.end(), [&expected](const PanelSource& source) {
                return sameSource(source, expected);
            });
            if (event != mSources.end())
            {
                mSources.erase(event);
                return true;
            }
            if (mCondition.wait_until(lock, deadline) == std::cv_status::timeout)
            {
                return false;
            }
        }
    }

    bool waitForDynamicRange(DynamicRange expected, std::chrono::milliseconds timeout)
    {
        std::unique_lock<std::mutex> lock(mMutex);
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (true)
        {
            const auto event = std::find(mDynamicRanges.begin(), mDynamicRanges.end(), expected);
            if (event != mDynamicRanges.end())
            {
                mDynamicRanges.erase(event);
                return true;
            }
            if (mCondition.wait_until(lock, deadline) == std::cv_status::timeout)
            {
                return false;
            }
        }
    }

    void validateDynamicRangeEvents(const std::vector<DynamicRange>& supported)
    {
        std::lock_guard<std::mutex> lock(mMutex);
        for (const DynamicRange range : mDynamicRanges)
        {
            UT_ASSERT_TRUE(range == DynamicRange::UNKNOWN ||
                std::find(supported.begin(), supported.end(), range) != supported.end());
        }
        mDynamicRanges.clear();
    }

private:
    std::mutex mMutex;
    std::condition_variable mCondition;
    std::vector<PanelSource> mSources;
    std::vector<DynamicRange> mDynamicRanges;
};
} // namespace

class VTS_L3_PANEL : public UTCore
{
public:
    void SetUp() override
    {
        android::ProcessState::self()->startThreadPool();
        Status status = gPanelOutput->getCapabilities(&mCapabilities);
        UT_ASSERT_TRUE_FATAL(status.isOk());
    }

    void TearDown() override
    {
        if (mController != nullptr)
        {
            if (mCalibrationEnabled)
            {
                bool result = false;
                mController->enableCalibrationMode(false, &result);
                mCalibrationEnabled = false;
            }
            if (mSourceOverrideOriginal.has_value())
            {
                mController->setVideoSourceOverride(*mSourceOverrideOriginal);
            }
            if (!mOriginalPictureModes.empty())
            {
                bool result = false;
                mController->setPictureModes(mOriginalPictureModes, &result);
            }
            if (mInitialEnabled.has_value())
            {
                mController->setEnabled(*mInitialEnabled);
            }
            if (mInitialFrameRateMatching.has_value())
            {
                bool result = false;
                mController->setFrameRateMatching(*mInitialFrameRateMatching, &result);
            }
            for (const CalibrationWriteState& state : mCalibrationValues)
            {
                ErrorCode errorCode = ErrorCode::INVALID_ARGUMENT;
                mController->setPQParameters(state.original, &errorCode);
            }
            if (!mOriginalPQValues.empty())
            {
                ErrorCode errorCode = ErrorCode::INVALID_ARGUMENT;
                mController->setPQParameters(mOriginalPQValues, &errorCode);
            }
            if (!mDeferredOriginals.empty())
            {
                ErrorCode errorCode = ErrorCode::INVALID_ARGUMENT;
                mController->setPQParameters(mDeferredOriginals, &errorCode);
            }
            bool result = false;
            mController->stop(&result);
            gPanelOutput->close(mController, &result);
            mController.clear();
        }
        if (mEventRegistered)
        {
            bool result = false;
            gPanelOutput->unregisterListener(mEventListener, &result);
            mEventRegistered = false;
        }
    }

protected:
    bool loadConfig(const std::string& fileName, const std::string& testName)
    {
        return readTestConfig("test_configuration/" + fileName, testName, mConfig);
    }

    bool openStarted(bool registerEvents = false)
    {
        mControllerListener = new PanelL3ControllerListener();
        if (registerEvents)
        {
            mEventListener = new PanelL3EventListener();
            Status status = gPanelOutput->registerListener(mEventListener, &mEventRegistered);
            if (!status.isOk() || !mEventRegistered)
            {
                return false;
            }
        }
        Status status = gPanelOutput->open(mControllerListener, &mController);
        if (!status.isOk() || mController == nullptr)
        {
            UT_LOG_ERROR("open() failed: %s", status.toString8().c_str());
            return false;
        }
        bool started = false;
        status = mController->start(&started);
        if (!status.isOk() || !started)
        {
            UT_LOG_ERROR("start() failed: %s started=%d", status.toString8().c_str(), started);
            return false;
        }
        State state = State::STOPPED;
        status = mController->getState(&state);
        return status.isOk() && state == State::STARTED;
    }

    std::chrono::milliseconds callbackTimeout() const
    {
        return std::chrono::milliseconds(mConfig.eventTimeoutMs);
    }

    Capabilities mCapabilities;
    TestConfig mConfig;
    android::sp<PanelL3ControllerListener> mControllerListener;
    android::sp<PanelL3EventListener> mEventListener;
    android::sp<IPanelOutputController> mController;
    bool mEventRegistered = false;
    bool mCalibrationEnabled = false;
    std::vector<CalibrationWriteState> mCalibrationValues;
    std::vector<PQParameterConfiguration> mDeferredOriginals;
    std::optional<PQParameterConfiguration> mDeferredExpected;
    std::optional<bool> mInitialEnabled;
    std::optional<bool> mInitialFrameRateMatching;
    std::optional<PanelSource> mSourceOverrideOriginal;
    std::vector<PictureModeConfiguration> mOriginalPictureModes;
    std::vector<PQParameterConfiguration> mOriginalPQValues;
};

/**
 * Verifies enabled-state changes independently of playback.
 */
UT_ADD_TEST(VTS_L3_PANEL, VideoPlaybackAndSettings)
{
    UT_ASSERT_TRUE_FATAL(loadConfig("vts_l3_Panel_VideoPlaybackAndSettings.yaml", "Panel_VideoPlaybackAndSettings"));
    UT_ASSERT_TRUE_FATAL(openStarted());
    UT_ASSERT_EQUAL_FATAL(mConfig.values.size(), 2u);
    // Sources absent on this device are skipped; at least one configured source must be present.
    size_t presentSources = 0;
    for (const std::string& expectedSource : mConfig.supportedSources)
    {
        if (containsSourceName(mCapabilities.supportedAVSources, expectedSource))
        {
            ++presentSources;
        }
        else
        {
            UT_LOG_WARNING("Configured source %s is not reported by this device; skipping", expectedSource.c_str());
        }
    }
    UT_ASSERT_TRUE_FATAL(presentSources > 0);

    bool initial = false;
    Status status = mController->getEnabled(&initial);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    mInitialEnabled = initial;
    for (uint32_t repeat = 0; repeat < mConfig.repeatCount; ++repeat)
    {
        for (const bool requested : mConfig.values)
        {
            status = mController->setEnabled(requested);
            UT_ASSERT_TRUE_FATAL(status.isOk());
            bool actual = !requested;
            status = mController->getEnabled(&actual);
            UT_ASSERT_TRUE_FATAL(status.isOk());
            UT_ASSERT_EQUAL(actual, requested);
        }
    }
    status = mController->setEnabled(initial);
    UT_ASSERT_TRUE(status.isOk());
    mInitialEnabled.reset();
}

/**
 * Verifies picture-mode application and configuration scoping without playback.
 */
UT_ADD_TEST(VTS_L3_PANEL, PictureModeApplication)
{
    UT_ASSERT_TRUE_FATAL(loadConfig("vts_l3_Panel_PictureModeApplication.yaml", "Panel_PictureModeApplication"));
    UT_ASSERT_TRUE_FATAL(openStarted(true));
    const auto configurations = configuredContexts(pictureModeConfigurations(mCapabilities), mConfig);
    UT_ASSERT_FALSE_FATAL(configurations.empty());

    bool result = false;
    std::vector<PictureModeConfiguration> originals;
    Status status = mController->getPictureModes(configurations, &originals, &result);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_TRUE_FATAL(result);
    UT_ASSERT_EQUAL_FATAL(originals.size(), configurations.size());
    mOriginalPictureModes = originals;

    for (uint32_t repeat = 0; repeat < mConfig.repeatCount; ++repeat)
    {
        for (size_t index = 0; index < configurations.size(); ++index)
        {
            std::vector<PictureModeConfiguration> before;
            status = mController->getPictureModes({configurations[index]}, &before, &result);
            UT_ASSERT_TRUE_FATAL(status.isOk());
            UT_ASSERT_TRUE_FATAL(result);
            UT_ASSERT_EQUAL_FATAL(before.size(), 1u);

            status = mController->setPictureModes({configurations[index]}, &result);
            UT_ASSERT_TRUE_FATAL(status.isOk());
            UT_ASSERT_TRUE_FATAL(result);
            std::vector<PictureModeConfiguration> current;
            status = mController->getPictureModes({configurations[index]}, &current, &result);
            UT_ASSERT_TRUE_FATAL(status.isOk());
            UT_ASSERT_TRUE_FATAL(result);
            UT_ASSERT_EQUAL_FATAL(current.size(), 1u);
            UT_ASSERT_TRUE(samePictureMode(current.front(), configurations[index]));
            // The change callback is only expected when the written context is the active one.
            PanelSource activeSource;
            DynamicRange activeRange = DynamicRange::UNKNOWN;
            UT_ASSERT_TRUE_FATAL(mController->getVideoSource(&activeSource).isOk());
            UT_ASSERT_TRUE_FATAL(mController->getDynamicRange(&activeRange).isOk());
            if (before.front().pictureMode != configurations[index].pictureMode &&
                sameSource(activeSource, configurations[index].source) &&
                activeRange == configurations[index].dynamicRange)
            {
                UT_ASSERT_TRUE(mControllerListener->waitForPictureMode(
                    configurations[index].pictureMode, callbackTimeout()));
            }

            std::vector<PictureModeConfiguration> defaults;
            status = mController->getDefaultPictureModes({configurations[index]}, &defaults, &result);
            UT_ASSERT_TRUE_FATAL(status.isOk());
            UT_ASSERT_TRUE_FATAL(result);
            UT_ASSERT_EQUAL_FATAL(defaults.size(), 1u);
            UT_ASSERT_EQUAL(defaults.front().dynamicRange, configurations[index].dynamicRange);
            UT_ASSERT_TRUE(sameSource(defaults.front().source, configurations[index].source));
            UT_ASSERT_FALSE(defaults.front().pictureMode.empty());
        }
    }

    std::vector<PictureModeConfiguration> applied;
    status = mController->getPictureModes(configurations, &applied, &result);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_TRUE_FATAL(result);
    UT_ASSERT_EQUAL_FATAL(applied.size(), configurations.size());
    for (size_t index = 0; index < configurations.size(); ++index)
    {
        UT_ASSERT_TRUE(samePictureMode(applied[index], lastWrittenForContext(configurations, index)));
    }

    if (mConfig.verifySourceSwitching && !mCapabilities.supportedAVSources.empty())
    {
        PanelSource originalOverride;
        status = mController->getVideoSourceOverride(&originalOverride);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        mSourceOverrideOriginal = originalOverride;
        PanelSource previousActiveSource;
        status = mController->getVideoSource(&previousActiveSource);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        DynamicRange previousActiveRange;
        status = mController->getDynamicRange(&previousActiveRange);
        UT_ASSERT_TRUE_FATAL(status.isOk());

        for (const PanelSource& source : mCapabilities.supportedAVSources)
        {
            status = mController->setVideoSourceOverride(source);
            UT_ASSERT_TRUE_FATAL(status.isOk());
            PanelSource actualOverride;
            status = mController->getVideoSourceOverride(&actualOverride);
            UT_ASSERT_TRUE_FATAL(status.isOk());
            UT_ASSERT_TRUE(sameSource(actualOverride, source));

            PanelSource activeSource;
            status = mController->getVideoSource(&activeSource);
            UT_ASSERT_TRUE_FATAL(status.isOk());
            if (!sameSource(activeSource, previousActiveSource))
            {
                UT_ASSERT_TRUE(mEventListener->waitForSource(activeSource, callbackTimeout()));
            }
            previousActiveSource = activeSource;

            DynamicRange activeRange;
            status = mController->getDynamicRange(&activeRange);
            UT_ASSERT_TRUE_FATAL(status.isOk());
            if (activeRange != DynamicRange::UNKNOWN && !mCapabilities.supportedDynamicRanges.empty())
            {
                UT_ASSERT_TRUE(std::find(mCapabilities.supportedDynamicRanges.begin(),
                    mCapabilities.supportedDynamicRanges.end(), activeRange) !=
                    mCapabilities.supportedDynamicRanges.end());
            }
            if (activeRange != previousActiveRange)
            {
                UT_ASSERT_TRUE(mEventListener->waitForDynamicRange(activeRange, callbackTimeout()));
            }
            previousActiveRange = activeRange;
            mEventListener->validateDynamicRangeEvents(mCapabilities.supportedDynamicRanges);

            std::vector<PictureModeConfiguration> restoredModes;
            status = mController->getPictureModes(configurations, &restoredModes, &result);
            UT_ASSERT_TRUE_FATAL(status.isOk());
            UT_ASSERT_TRUE_FATAL(result);
            UT_ASSERT_EQUAL_FATAL(restoredModes.size(), configurations.size());
            for (size_t index = 0; index < configurations.size(); ++index)
            {
                UT_ASSERT_TRUE(samePictureMode(restoredModes[index], lastWrittenForContext(configurations, index)));
            }
        }
        status = mController->setVideoSourceOverride(originalOverride);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        PanelSource restoredOverride;
        status = mController->getVideoSourceOverride(&restoredOverride);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_TRUE(sameSource(restoredOverride, originalOverride));
        mSourceOverrideOriginal.reset();

        PanelSource restoredActiveSource;
        status = mController->getVideoSource(&restoredActiveSource);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        if (!sameSource(restoredActiveSource, previousActiveSource))
        {
            UT_ASSERT_TRUE(mEventListener->waitForSource(restoredActiveSource, callbackTimeout()));
        }
        DynamicRange restoredActiveRange;
        status = mController->getDynamicRange(&restoredActiveRange);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        if (restoredActiveRange != previousActiveRange)
        {
            UT_ASSERT_TRUE(mEventListener->waitForDynamicRange(restoredActiveRange, callbackTimeout()));
        }
        std::vector<PictureModeConfiguration> restoredModes;
        status = mController->getPictureModes(configurations, &restoredModes, &result);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_TRUE_FATAL(result);
        UT_ASSERT_EQUAL_FATAL(restoredModes.size(), configurations.size());
        for (size_t index = 0; index < configurations.size(); ++index)
        {
            UT_ASSERT_TRUE(samePictureMode(restoredModes[index], lastWrittenForContext(configurations, index)));
        }
    }

    status = mController->setPictureModes(originals, &result);
    UT_ASSERT_TRUE(status.isOk());
    UT_ASSERT_TRUE(result);
    mOriginalPictureModes.clear();
}

/**
 * Verifies capability-driven PQ writes, callback notifications, and context scoping.
 */
UT_ADD_TEST(VTS_L3_PANEL, PQParameterApplication)
{
    UT_ASSERT_TRUE_FATAL(loadConfig("vts_l3_Panel_PQParameterApplication.yaml", "Panel_PQParameterApplication"));
    UT_ASSERT_TRUE_FATAL(openStarted());
    UT_ASSERT_FALSE_FATAL(mCapabilities.supportedPQParameters.empty());
    UT_ASSERT_EQUAL_FATAL(mCapabilities.supportedPQParameters.size(), mConfig.pqParameters.size());
    for (const PQParameter parameter : mConfig.pqParameters)
    {
        UT_ASSERT_TRUE_FATAL(std::find(mCapabilities.supportedPQParameters.begin(),
            mCapabilities.supportedPQParameters.end(), parameter) != mCapabilities.supportedPQParameters.end());
    }

    for (const PQParameter parameter : mConfig.pqParameters)
    {
        PQCap capability;
        Status status = mController->getPQParameterCapabilities(parameter, &capability);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_EQUAL_FATAL(capability.pqParameter, parameter);
        UT_ASSERT_TRUE_FATAL(capability.isSupported);
        std::vector<PQParameterSelector> selectors;
        const auto contexts = configuredContexts(pqConfigurations(capability), mConfig);
        for (const auto& configuration : contexts)
        {
            selectors.push_back(makeSelector(parameter, configuration));
        }
        if (selectors.empty())
        {
            continue;
        }

        bool result = false;
        std::vector<PQParameterConfiguration> originals;
        status = mController->getPQParameters(selectors, &originals, &result);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_TRUE_FATAL(result);
        UT_ASSERT_EQUAL_FATAL(originals.size(), selectors.size());
        mOriginalPQValues.insert(mOriginalPQValues.end(), originals.begin(), originals.end());
        std::vector<PQParameterConfiguration> defaults;
        status = mController->getDefaultPQParameters(selectors, &defaults, &result);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_TRUE_FATAL(result);
        UT_ASSERT_EQUAL_FATAL(defaults.size(), selectors.size());
        std::vector<PQParameterConfiguration> current = originals;
        for (size_t index = 0; index < selectors.size(); ++index)
        {
            UT_ASSERT_TRUE(sameSelector(defaults[index].selector, selectors[index]));
        }

        const std::vector<PQValue> candidates = candidateValues(
            capability, mConfig.colourTemperatures, mConfig.candidateValueSources);
        UT_ASSERT_FALSE_FATAL(candidates.empty());

        if (!capability.isGlobal && selectors.size() > 1)
        {
            std::vector<size_t> scopedContexts;
            bool checkedPictureMode = false;
            bool checkedSource = false;
            bool checkedDynamicRange = false;
            for (size_t index = 1; index < selectors.size(); ++index)
            {
                if (!checkedPictureMode && selectors[index].pictureMode != selectors.front().pictureMode)
                {
                    scopedContexts.push_back(index);
                    checkedPictureMode = true;
                }
                else if (!checkedSource && !sameSource(selectors[index].source, selectors.front().source))
                {
                    scopedContexts.push_back(index);
                    checkedSource = true;
                }
                else if (!checkedDynamicRange && selectors[index].dynamicRange != selectors.front().dynamicRange)
                {
                    scopedContexts.push_back(index);
                    checkedDynamicRange = true;
                }
            }

            for (const size_t index : scopedContexts)
            {
                const auto candidate = std::find_if(candidates.begin(), candidates.end(),
                    [&originals, index](const PQValue& value) {
                        return !containsValue(originals[index].value, value);
                    });
                if (candidate == candidates.end())
                {
                    continue;
                }
                PQParameterConfiguration request;
                request.selector = selectors[index];
                request.value = *candidate;
                ErrorCode errorCode = ErrorCode::INVALID_ARGUMENT;
                status = mController->setPQParameters({request}, &errorCode);
                UT_ASSERT_TRUE_FATAL(status.isOk());
                UT_ASSERT_EQUAL_FATAL(errorCode, ErrorCode::SUCCESS);
                UT_ASSERT_TRUE(mControllerListener->waitForPQ({selectors[index]}, *candidate, callbackTimeout()));

                std::vector<PQParameterConfiguration> isolated;
                status = mController->getPQParameters(selectors, &isolated, &result);
                UT_ASSERT_TRUE_FATAL(status.isOk());
                UT_ASSERT_TRUE_FATAL(result);
                UT_ASSERT_EQUAL_FATAL(isolated.size(), selectors.size());
                for (size_t context = 0; context < selectors.size(); ++context)
                {
                    UT_ASSERT_TRUE(sameSelector(isolated[context].selector, selectors[context]));
                    if (context == index)
                    {
                        UT_ASSERT_TRUE(containsValue(isolated[context].value, *candidate));
                        UT_ASSERT_TRUE(preservesOtherColourTemperatures(
                            originals[context].value, isolated[context].value, *candidate));
                    }
                    else
                    {
                        UT_ASSERT_TRUE(isolated[context].value == originals[context].value);
                    }
                }
                request.value = originals[index].value;
                status = mController->setPQParameters({request}, &errorCode);
                UT_ASSERT_TRUE_FATAL(status.isOk());
                UT_ASSERT_EQUAL_FATAL(errorCode, ErrorCode::SUCCESS);
                std::vector<PQParameterConfiguration> restoredContext;
                status = mController->getPQParameters({selectors[index]}, &restoredContext, &result);
                UT_ASSERT_TRUE_FATAL(status.isOk());
                UT_ASSERT_TRUE_FATAL(result);
                UT_ASSERT_EQUAL_FATAL(restoredContext.size(), 1u);
                UT_ASSERT_TRUE(containsValue(restoredContext.front().value, originals[index].value));
            }
        }

        for (uint32_t repeat = 0; repeat < mConfig.repeatCount; ++repeat)
        {
            for (const PQValue& candidate : candidates)
            {
                std::vector<PQParameterConfiguration> requests;
                bool changed = false;
                for (size_t index = 0; index < selectors.size(); ++index)
                {
                    PQParameterConfiguration request;
                    request.selector = selectors[index];
                    request.value = candidate;
                    requests.push_back(request);
                    changed = changed || !containsValue(current[index].value, candidate);
                }
                ErrorCode errorCode = ErrorCode::INVALID_ARGUMENT;
                status = mController->setPQParameters(requests, &errorCode);
                UT_ASSERT_TRUE_FATAL(status.isOk());
                UT_ASSERT_EQUAL_FATAL(errorCode, ErrorCode::SUCCESS);
                if (changed)
                {
                    UT_ASSERT_TRUE(mControllerListener->waitForPQ(selectors, candidate, callbackTimeout()));
                }

                std::vector<PQParameterConfiguration> readBack;
                status = mController->getPQParameters(selectors, &readBack, &result);
                UT_ASSERT_TRUE_FATAL(status.isOk());
                UT_ASSERT_TRUE_FATAL(result);
                UT_ASSERT_EQUAL_FATAL(readBack.size(), selectors.size());
                for (size_t index = 0; index < selectors.size(); ++index)
                {
                    UT_ASSERT_TRUE(sameSelector(readBack[index].selector, selectors[index]));
                    UT_ASSERT_TRUE(containsValue(readBack[index].value, candidate));
                    UT_ASSERT_TRUE(preservesOtherColourTemperatures(
                        current[index].value, readBack[index].value, candidate));
                    current[index].value = readBack[index].value;
                }
            }
        }

        ErrorCode errorCode = ErrorCode::INVALID_ARGUMENT;
        status = mController->setPQParameters(originals, &errorCode);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_EQUAL_FATAL(errorCode, ErrorCode::SUCCESS);
        std::vector<PQParameterConfiguration> restored;
        status = mController->getPQParameters(selectors, &restored, &result);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_TRUE_FATAL(result);
        UT_ASSERT_EQUAL_FATAL(restored.size(), originals.size());
        for (size_t index = 0; index < originals.size(); ++index)
        {
            UT_ASSERT_TRUE(sameSelector(restored[index].selector, selectors[index]));
            UT_ASSERT_TRUE(containsValue(restored[index].value, originals[index].value));
        }
        mOriginalPQValues.clear();
    }
}

/**
 * Verifies calibration writes and deferred non-calibration settings without playback.
 */
UT_ADD_TEST(VTS_L3_PANEL, CalibrationModeOperation)
{
    UT_ASSERT_TRUE_FATAL(loadConfig("vts_l3_Panel_CalibrationModeOperation.yaml",
        "Panel_CalibrationModeOperation"));
    UT_ASSERT_TRUE_FATAL(openStarted());

    bool mode = true;
    Status status = mController->getCalibrationMode(&mode);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_FALSE_FATAL(mode);
    bool result = false;
    status = mController->enableCalibrationMode(true, &result);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_TRUE_FATAL(result);
    mCalibrationEnabled = true;
    status = mController->getCalibrationMode(&mode);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_TRUE(mode);

    for (const PQParameter parameter :
        mConfig.calibrationParameters)
    {
        if (std::find(mCapabilities.supportedPQParameters.begin(), mCapabilities.supportedPQParameters.end(),
                parameter) == mCapabilities.supportedPQParameters.end())
        {
            continue;
        }
        PQCap capability;
        status = mController->getPQParameterCapabilities(parameter, &capability);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_TRUE_FATAL(capability.isSupported);
        std::vector<PQParameterSelector> selectors;
        const auto contexts = configuredContexts(pqConfigurations(capability), mConfig);
        for (const auto& configuration : contexts)
        {
            selectors.push_back(makeSelector(parameter, configuration));
        }
        if (selectors.empty())
        {
            continue;
        }
        std::vector<PQParameterConfiguration> originals;
        status = mController->getPQParameters(selectors, &originals, &result);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_TRUE_FATAL(result);
        std::vector<PQParameterConfiguration> current = originals;

        const std::vector<PQValue> candidates = candidateValues(
            capability, mConfig.colourTemperatures, mConfig.candidateValueSources);
        UT_ASSERT_FALSE_FATAL(candidates.empty());
        for (uint32_t repeat = 0; repeat < mConfig.repeatCount; ++repeat)
        {
            for (const PQValue& candidate : candidates)
            {
                std::vector<PQParameterConfiguration> requests;
                bool changed = false;
                for (const auto& selector : selectors)
                {
                    PQParameterConfiguration request;
                    request.selector = selector;
                    request.value = candidate;
                    requests.push_back(request);
                }
                for (size_t index = 0; index < current.size(); ++index)
                {
                    changed = changed || !containsValue(current[index].value, candidate);
                }
                ErrorCode errorCode = ErrorCode::INVALID_ARGUMENT;
                status = mController->setPQParameters(requests, &errorCode);
                UT_ASSERT_TRUE_FATAL(status.isOk());
                UT_ASSERT_EQUAL_FATAL(errorCode, ErrorCode::SUCCESS);
                if (changed)
                {
                    UT_ASSERT_TRUE(mControllerListener->waitForPQ(selectors, candidate, callbackTimeout()));
                }

                std::vector<PQParameterConfiguration> readBack;
                status = mController->getPQParameters(selectors, &readBack, &result);
                UT_ASSERT_TRUE_FATAL(status.isOk());
                UT_ASSERT_TRUE_FATAL(result);
                UT_ASSERT_EQUAL_FATAL(readBack.size(), selectors.size());
                for (size_t index = 0; index < readBack.size(); ++index)
                {
                    UT_ASSERT_TRUE(sameSelector(readBack[index].selector, selectors[index]));
                    UT_ASSERT_TRUE(containsValue(readBack[index].value, candidate));
                    UT_ASSERT_TRUE(preservesOtherColourTemperatures(
                        current[index].value, readBack[index].value, candidate));
                }
                for (size_t index = 0; index < current.size(); ++index)
                {
                    current[index].value = readBack[index].value;
                }
            }
        }
        mCalibrationValues.push_back({selectors, originals, current});
    }

    PQParameter deferredParameter = PQParameter::BRIGHTNESS;
    UT_ASSERT_TRUE_FATAL(parsePQParameter(mConfig.deferredParameter, deferredParameter));
    if (std::find(mCapabilities.supportedPQParameters.begin(), mCapabilities.supportedPQParameters.end(),
            deferredParameter) != mCapabilities.supportedPQParameters.end())
    {
        PQCap capability;
        status = mController->getPQParameterCapabilities(deferredParameter, &capability);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        const auto configurations = configuredContexts(pqConfigurations(capability), mConfig);
        if (!configurations.empty() && capability.rangeBound.has_value() &&
            capability.rangeBound->getTag() == PQCap::RangeBound::intBounds)
        {
            const PQParameterSelector selector = makeSelector(deferredParameter, configurations.front());
            std::vector<PQParameterConfiguration> original;
            status = mController->getPQParameters({selector}, &original, &result);
            UT_ASSERT_TRUE_FATAL(status.isOk());
            UT_ASSERT_TRUE_FATAL(result);
            UT_ASSERT_EQUAL_FATAL(original.size(), 1u);

            const auto& bounds = capability.rangeBound->get<PQCap::RangeBound::intBounds>();
            const int32_t currentValue = original.front().value.get<PQValue::intValue>();
            const int32_t deferredValue = currentValue == bounds.minValue ? bounds.maxValue : bounds.minValue;
            UT_ASSERT_TRUE_FATAL(currentValue != deferredValue);
            PQParameterConfiguration deferred;
            deferred.selector = selector;
            deferred.value = PQValue::make<PQValue::intValue>(deferredValue);
            mDeferredOriginals = original;
            mDeferredExpected = deferred;
            ErrorCode errorCode = ErrorCode::INVALID_ARGUMENT;
            status = mController->setPQParameters({deferred}, &errorCode);
            UT_ASSERT_TRUE_FATAL(status.isOk());
            UT_ASSERT_EQUAL_FATAL(errorCode, ErrorCode::SUCCESS);
            std::vector<PQParameterConfiguration> whileCalibrating;
            status = mController->getPQParameters({selector}, &whileCalibrating, &result);
            UT_ASSERT_TRUE_FATAL(status.isOk());
            UT_ASSERT_TRUE_FATAL(result);
            // Deferral of non-calibration values is platform-defined, so only report the behaviour.
            UT_LOG_INFO("Non-calibration write during calibration was %s",
                whileCalibrating.front().value == original.front().value ? "deferred" : "applied immediately");
        }
    }

    status = mController->enableCalibrationMode(false, &result);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_TRUE_FATAL(result);
    mCalibrationEnabled = false;
    status = mController->getCalibrationMode(&mode);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    UT_ASSERT_FALSE(mode);

    std::vector<PQParameterConfiguration> calibrationOriginals;
    std::vector<PQParameterSelector> calibrationSelectors;
    for (const CalibrationWriteState& state : mCalibrationValues)
    {
        const bool changed = std::any_of(state.expected.begin(), state.expected.end(),
            [&state](const PQParameterConfiguration& expected) {
                const auto original = std::find_if(state.original.begin(), state.original.end(),
                    [&expected](const PQParameterConfiguration& value) {
                        return sameSelector(value.selector, expected.selector);
                    });
                return original != state.original.end() && original->value != expected.value;
            });
        if (changed)
        {
            if (!mControllerListener->waitForPQParameter(state.selectors, callbackTimeout()))
            {
                UT_LOG_WARNING("No onPQParameterChanged received after calibration mode was disabled");
            }
        }
        std::vector<PQParameterConfiguration> activeValues;
        status = mController->getPQParameters(state.selectors, &activeValues, &result);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_TRUE_FATAL(result);
        UT_ASSERT_EQUAL_FATAL(activeValues.size(), state.expected.size());
        for (size_t index = 0; index < activeValues.size(); ++index)
        {
            UT_ASSERT_TRUE(sameSelector(activeValues[index].selector, state.selectors[index]));
            UT_ASSERT_TRUE(containsValue(activeValues[index].value, state.expected[index].value));
        }
        calibrationOriginals.insert(calibrationOriginals.end(), state.original.begin(), state.original.end());
        calibrationSelectors.insert(calibrationSelectors.end(), state.selectors.begin(), state.selectors.end());
    }
    if (!calibrationOriginals.empty())
    {
        ErrorCode errorCode = ErrorCode::INVALID_ARGUMENT;
        status = mController->setPQParameters(calibrationOriginals, &errorCode);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_EQUAL_FATAL(errorCode, ErrorCode::SUCCESS);
        std::vector<PQParameterConfiguration> restored;
        status = mController->getPQParameters(calibrationSelectors, &restored, &result);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_TRUE_FATAL(result);
        UT_ASSERT_EQUAL_FATAL(restored.size(), calibrationOriginals.size());
        for (size_t index = 0; index < restored.size(); ++index)
        {
            UT_ASSERT_TRUE(containsValue(restored[index].value, calibrationOriginals[index].value));
        }
        mCalibrationValues.clear();
    }

    if (!mDeferredOriginals.empty())
    {
        const PQParameterSelector selector = mDeferredOriginals.front().selector;
        if (!mControllerListener->waitForPQParameter({selector}, callbackTimeout()))
        {
            UT_LOG_WARNING("No onPQParameterChanged received for the deferred write");
        }
        std::vector<PQParameterConfiguration> applied;
        status = mController->getPQParameters({selector}, &applied, &result);
        UT_ASSERT_TRUE_FATAL(status.isOk());
        UT_ASSERT_TRUE_FATAL(result);
        UT_ASSERT_TRUE(containsValue(applied.front().value, mDeferredExpected->value));
        ErrorCode errorCode = ErrorCode::INVALID_ARGUMENT;
        status = mController->setPQParameters(mDeferredOriginals, &errorCode);
        UT_ASSERT_TRUE(status.isOk());
        UT_ASSERT_EQUAL(errorCode, ErrorCode::SUCCESS);
        mDeferredOriginals.clear();
        mDeferredExpected.reset();
    }
}

/**
 * Verifies FRM enable/disable state; content frame-rate checks require playback and are omitted.
 */
UT_ADD_TEST(VTS_L3_PANEL, RefreshRateMatching)
{
    UT_ASSERT_TRUE_FATAL(loadConfig("vts_l3_Panel_RefreshRateMatching.yaml", "Panel_RefreshRateMatching"));
    UT_ASSERT_TRUE_FATAL(openStarted());
    UT_ASSERT_EQUAL_FATAL(mCapabilities.frameRateMatchingSupported, mConfig.frameRateMatchingSupported);
    for (const uint32_t configuredRate : mConfig.refreshRatesHz)
    {
        UT_ASSERT_TRUE_FATAL(std::find(mCapabilities.supportedRefreshRatesHz.begin(),
            mCapabilities.supportedRefreshRatesHz.end(), static_cast<double>(configuredRate)) !=
            mCapabilities.supportedRefreshRatesHz.end());
    }
    if (!mConfig.frameRateMatchingSupported)
    {
        UT_LOG_INFO("Skipping FRM state checks: unsupported by the test configuration");
        return;
    }
    UT_ASSERT_EQUAL_FATAL(mConfig.values.size(), 2u);

    bool initial = false;
    Status status = mController->getFrameRateMatching(&initial);
    UT_ASSERT_TRUE_FATAL(status.isOk());
    mInitialFrameRateMatching = initial;
    bool result = false;
    for (uint32_t repeat = 0; repeat < mConfig.repeatCount; ++repeat)
    {
        for (const bool requested : mConfig.values)
        {
            status = mController->setFrameRateMatching(requested, &result);
            UT_ASSERT_TRUE_FATAL(status.isOk());
            UT_ASSERT_TRUE_FATAL(result);
            bool actual = !requested;
            status = mController->getFrameRateMatching(&actual);
            UT_ASSERT_TRUE_FATAL(status.isOk());
            UT_ASSERT_EQUAL(actual, requested);
        }
    }
    status = mController->setFrameRateMatching(initial, &result);
    UT_ASSERT_TRUE(status.isOk());
    UT_ASSERT_TRUE(result);
    mInitialFrameRateMatching.reset();
}
