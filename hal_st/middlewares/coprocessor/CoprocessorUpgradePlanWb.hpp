#pragma once

#include "hal_st/middlewares/coprocessor/CoprocessorImageWb.hpp"
#include "hal_st/middlewares/coprocessor/FirmwareUpgradeServicesWb.hpp"
#include "infra/util/BoundedVector.hpp"
#include "infra/util/MemoryRange.hpp"
#include <cstdint>
#include <optional>

namespace hal
{
    struct StagedCoprocessorImage
    {
        uint8_t slot = 0;
        uint32_t size = 0;
        CoprocessorImageFooter footer;
    };

    enum class UpgradeAction : uint8_t
    {
        installFirmwareUpgradeServices,
        deleteWirelessStack,
        installWirelessStack,
        startWirelessStack
    };

    struct UpgradeStep
    {
        UpgradeAction action = UpgradeAction::startWirelessStack;
        uint8_t slot = 0;
        CoprocessorVersion target;

        bool operator==(const UpgradeStep& other) const = default;
    };

    enum class PlanRefusal : uint8_t
    {
        none,
        nothingToDo,
        intermediateMissing,
        stackNeedsNewerServices,
        pendingUpgradeWithoutImage,
        doesNotFit,
        layoutOverlap,
        secureAreaNotReleased
    };

    struct UpgradePlan
    {
        static constexpr std::size_t maxSteps = 6;

        PlanRefusal refusal = PlanRefusal::none;
        infra::BoundedVector<UpgradeStep>::WithMaxSize<maxSteps> steps;
    };

    struct PlanOptions
    {
        bool allowWirelessStackDowngrade = false;
    };

    struct InstallLimits
    {
        uint32_t lowestAddress = 0;
        uint32_t flashSize = 0;
        uint32_t sectorSize = 0;
        uint32_t lowestSecureFlashStartWithoutStack = 0;
        uint32_t firmwareUpgradeServicesStart = 0;
    };

    bool SecureAreaNotReleased(const CoprocessorInformation& information, const InstallLimits& limits);

    uint32_t SecureFlashStartForInstall(const CoprocessorInformation& information, const StagedCoprocessorImage& image, const InstallLimits& limits);

    std::optional<uint32_t> CoprocessorInstallAddress(const StagedCoprocessorImage& image, uint32_t secureFlashStart, CoprocessorVersion runningServices, const InstallLimits& limits);

    UpgradePlan MakeCoprocessorUpgradePlan(const CoprocessorInformation& information, infra::MemoryRange<const StagedCoprocessorImage> images, const InstallLimits& limits, const PlanOptions& options = PlanOptions());
}
