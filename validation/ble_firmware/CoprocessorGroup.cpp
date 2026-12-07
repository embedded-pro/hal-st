#include "validation/ble_firmware/CoprocessorGroup.hpp"
#include "hal_st/middlewares/ble_middleware/BondStorageSt.hpp"
#include "hal_st/middlewares/ble_middleware/SystemTransportLayerWb.hpp"
#include "services/ble/BondStorageSynchronizer.hpp"
#include "services/ble/VolatileBondStorage.hpp"
#include "services/util/ConfigurationStore.hpp"
#include "validation/ble_firmware/BleController.hpp"
#include "validation/ble_firmware/BleRoles.hpp"
#include <chrono>

namespace validation
{
    namespace
    {
        using services::HilStatus;

        constexpr std::array<hal::WirelessCoprocessorUpgradeWb::Region, 1> applicationRegions{ { { 0, 0x40000 } } };
        constexpr std::array<hal::CoprocessorImageStagingWb::Slot, 3> slots{ { { 64, 7 }, { 71, 38 }, { 109, 38 } } };
        constexpr uint32_t defaultJournalPage = 147;
        constexpr uint32_t stagingStepTimeoutMs = 30'000;

        uint32_t SecureFlashStartPage()
        {
            FLASH_OBProgramInitTypeDef optionBytes{};
            HAL_FLASHEx_OBGetConfig(&optionBytes);
            return (optionBytes.SecureFlashStartAddr - FLASH_BASE) / FLASH_PAGE_SIZE;
        }

        std::optional<hal::SystemTransportLayerWb> transport;

        enum class FusCommand : uint8_t
        {
            remove,
            upgrade,
            start
        };

        constexpr std::array<services::HilChoice<FusCommand>, 3> fusCommandChoices{ {
            { "delete", FusCommand::remove },
            { "upgrade", FusCommand::upgrade },
            { "start", FusCommand::start },
        } };

        const char* ToText(hal::WirelessCoprocessorUpgradeWb::Result result)
        {
            constexpr std::array<const char*, 6> names{ "idle", "stepdone", "plandone", "stepfailed", "powercyclerequired", "secureareanotreleased" };
            return names[static_cast<uint8_t>(result)];
        }

        const char* ToText(hal::UpgradeAction action)
        {
            constexpr std::array<const char*, 4> names{ "installfus", "deletestack", "installstack", "startstack" };
            return names[static_cast<uint8_t>(action)];
        }

        const char* ToText(hal::PlanRefusal refusal)
        {
            constexpr std::array<const char*, 8> names{ "none", "nothingtodo", "intermediatemissing", "stackneedsnewerservices", "pendingupgradewithoutimage", "doesnotfit", "layoutoverlap", "secureareanotreleased" };
            return names[static_cast<uint8_t>(refusal)];
        }

        const char* ToText(hal::CoprocessorImageError error)
        {
            constexpr std::array<const char*, 5> names{ "none", "sizeinvalid", "footernotfound", "typeunknown", "integrityfailed" };
            return names[static_cast<uint8_t>(error)];
        }

        void Print(services::HilResponse::Line& line, hal::CoprocessorVersion version)
        {
            line << static_cast<uint32_t>(version.major) << "." << static_cast<uint32_t>(version.minor) << "." << static_cast<uint32_t>(version.sub);
        }

        void PrintInformation(services::HilResponse::Line& line, const hal::CoprocessorInformation& information)
        {
            line << " running=" << (information.runningFirmware == hal::RunningFirmware::wirelessStack ? "ws" : "fus") << " fus=";
            Print(line, information.firmwareUpgradeServices);
            line << " stack=";
            if (information.wirelessStack)
                Print(line, *information.wirelessStack);
            else
                line << "-";
            line << " sfsa=" << information.secureFlashStart << " pending=" << (information.firmwareUpgradeServicesUpgradePending ? "1" : "0") << " last=";
            if (information.lastFirmwareUpgradeServicesState)
                line << static_cast<uint32_t>(*information.lastFirmwareUpgradeServicesState);
            else
                line << "-";
        }
    }

    CoprocessorCommands::CrcIntegrity::CrcIntegrity(uint32_t expected)
        : expected(expected)
    {}

    void CoprocessorCommands::CrcIntegrity::Start()
    {
        crc.Reset();
    }

    void CoprocessorCommands::CrcIntegrity::Update(infra::ConstByteRange data)
    {
        crc.Update(data);
    }

    bool CoprocessorCommands::CrcIntegrity::Passed()
    {
        return crc.Result() == expected;
    }

    CoprocessorCommands::CoprocessorCommands(services::HilContext& context)
        : services::TerminalCommands(context.terminal)
        , context(context)
        , pending(context.response)
        , commands{ {
              services::HilBind<CoprocessorCommands, &CoprocessorCommands::Open>("copro.open", "[journal=<page>]", *this, context.response),
              services::HilBind<CoprocessorCommands, &CoprocessorCommands::Info>("copro.info", "", *this, context.response),
              services::HilBind<CoprocessorCommands, &CoprocessorCommands::Status>("copro.status", "", *this, context.response),
              services::HilBind<CoprocessorCommands, &CoprocessorCommands::Fus>("copro.fus", "delete|upgrade|start", *this, context.response),
              services::HilBind<CoprocessorCommands, &CoprocessorCommands::Layout>("copro.layout", "", *this, context.response),
              services::HilBind<CoprocessorCommands, &CoprocessorCommands::Begin>("copro.begin", "<slot> <size>", *this, context.response),
              services::HilBind<CoprocessorCommands, &CoprocessorCommands::Write>("copro.write", "<hex>", *this, context.response),
              services::HilBind<CoprocessorCommands, &CoprocessorCommands::End>("copro.end", "crc=<n>", *this, context.response),
              services::HilBind<CoprocessorCommands, &CoprocessorCommands::Discard>("copro.discard", "<slot>", *this, context.response),
              services::HilBind<CoprocessorCommands, &CoprocessorCommands::Erase>("copro.erase", "<page> <count>", *this, context.response),
              services::HilBind<CoprocessorCommands, &CoprocessorCommands::Plan>("copro.plan", "[downgrade=0|1]", *this, context.response),
              services::HilBind<CoprocessorCommands, &CoprocessorCommands::Start>("copro.start", "[downgrade=0|1]", *this, context.response),
          } }
    {}

    infra::MemoryRange<const CoprocessorCommands::Command> CoprocessorCommands::Commands()
    {
        return infra::MakeRange(commands);
    }

    HilStatus CoprocessorCommands::Open(const services::HilArguments& arguments)
    {
        if (!arguments.Shape(0, 0, { "journal" }))
            return HilStatus::usage;

        auto status = HilStatus::done;
        uint32_t page = defaultJournalPage;
        arguments.Number("journal", page, slots.back().firstSector + slots.back().numberOfSectors, std::min<uint32_t>(FLASH_SIZE / FLASH_PAGE_SIZE - 2, SecureFlashStartPage() - 1), status);

        if (status != HilStatus::done)
            return status;

        if (upgrade || !ClaimWirelessCoprocessor())
            return HilStatus::busy;

        Construct(page);
        StartTransport();
        context.response.Ok() << " journal=" << page;
        return HilStatus::done;
    }

    void CoprocessorCommands::Construct(uint32_t page)
    {
        journalPage = page;
        const auto* flashStart = reinterpret_cast<const uint8_t*>(FLASH_BASE);
        internalFlash.emplace(FLASH_SIZE / FLASH_PAGE_SIZE, FLASH_PAGE_SIZE, infra::ConstByteRange(flashStart, flashStart + FLASH_SIZE));
        flash.emplace(*internalFlash, watchdog, hal::FlashCoordinatedWithWirelessStack::WirelessStack::starting);
        staging.emplace(*flash, infra::MakeRange(slots));
        upgrade.emplace(*flash, page, *staging, firmwareUpgradeServices, infra::MakeRange(applicationRegions), [this](hal::WirelessCoprocessorUpgradeWb::Outcome outcome)
            {
                Outcome(outcome);
            });
    }

    void CoprocessorCommands::StartTransport()
    {
        static services::ConfigurationStoreStub configurationStore;
        static services::VolatileBondStorage::WithMaxBonds<bleMaxBonds> volatileBondStorage;
        static hal::BondStorageSt bondStorageSt{ bleMaxBonds };
        static std::array<uint8_t, hal::SystemTransportLayerWb::bondBlobSize> bondBlob{};
        static infra::ByteRange bondBlobRange{ infra::MakeRange(bondBlob) };
        static infra::Creator<services::BondStorageSynchronizer, services::BondStorageSynchronizerImpl, void()> bondStorageSynchronizerCreator{
            [](std::optional<services::BondStorageSynchronizerImpl>& value)
            {
                value.emplace(volatileBondStorage, bondStorageSt);
            }
        };

        transport.emplace(
            services::ConfigurationStoreAccess<infra::ByteRange>{ configurationStore, bondBlobRange },
            bondStorageSynchronizerCreator,
            hal::SystemTransportLayerWb::Configuration{ bleMaxAttMtuSize, hal::SystemTransportLayerWb::RfWakeupClock::lowSpeedExternal, 1 },
            [this](services::BondStorageSynchronizer&)
            {
                flash->WirelessStackReady();
                Resume(hal::RunningFirmware::wirelessStack);
            });

        transport->OnFirmwareUpgradeServicesRunning([this]()
            {
                flash->FirmwareUpgradeServicesReady();
                Resume(hal::RunningFirmware::firmwareUpgradeServices);
            });
    }

    void CoprocessorCommands::Resume(hal::RunningFirmware runningFirmware)
    {
        context.response.Event("copro") << " running" << (runningFirmware == hal::RunningFirmware::wirelessStack ? "=ws" : "=fus");
        upgrade->Resume(runningFirmware);
    }

    void CoprocessorCommands::Outcome(const hal::WirelessCoprocessorUpgradeWb::Outcome& outcome)
    {
        ready = outcome.result != hal::WirelessCoprocessorUpgradeWb::Result::stepDone;
        powerCycleRequired = powerCycleRequired || outcome.result == hal::WirelessCoprocessorUpgradeWb::Result::powerCycleRequired;

        auto line = context.response.Event("copro");
        line << " outcome=" << ToText(outcome.result) << " step=" << static_cast<uint32_t>(outcome.step) << " action=" << ToText(outcome.action);
        PrintInformation(line, outcome.information);
        line << " fusstate=" << static_cast<uint32_t>(outcome.lastStatus.state) << " fuserror=" << static_cast<uint32_t>(outcome.lastStatus.errorCode);
    }

    HilStatus CoprocessorCommands::NeedReady() const
    {
        if (!upgrade)
            return HilStatus::notOpen;

        return ready && !pending.Busy() ? HilStatus::done : HilStatus::busy;
    }

    HilStatus CoprocessorCommands::NeedChangeAllowed() const
    {
        if (auto status = NeedReady(); status != HilStatus::done)
            return status;

        return powerCycleRequired ? HilStatus::busy : HilStatus::done;
    }

    HilStatus CoprocessorCommands::Info(const services::HilArguments& arguments)
    {
        if (!arguments.Shape(0, 0, {}))
            return HilStatus::usage;

        if (auto status = NeedReady(); status != HilStatus::done)
            return status;

        auto line = context.response.Ok();
        PrintInformation(line, upgrade->Information());
        line << " journal=" << journalPage << " staged=";

        if (staging->Staged().empty())
            line << "-";

        for (const auto& image : staging->Staged())
        {
            line << (&image == staging->Staged().begin() ? "" : ",") << static_cast<uint32_t>(image.slot) << ":"
                 << (image.footer.type == hal::CoprocessorImageType::firmwareUpgradeServices ? "fus" : "stack") << ":";
            Print(line, image.footer.version);
        }

        return HilStatus::done;
    }

    HilStatus CoprocessorCommands::Status(const services::HilArguments& arguments)
    {
        if (!arguments.Shape(0, 0, {}))
            return HilStatus::usage;

        if (!upgrade)
            return HilStatus::notOpen;

        if (upgrade->Information().runningFirmware != hal::RunningFirmware::firmwareUpgradeServices)
            return HilStatus::unsupported;

        auto status = firmwareUpgradeServices.GetStatus();
        context.response.Ok() << " state=" << static_cast<uint32_t>(status.state) << " error=" << static_cast<uint32_t>(status.errorCode);
        return HilStatus::done;
    }

    HilStatus CoprocessorCommands::Fus(const services::HilArguments& arguments)
    {
        if (!arguments.Shape(1, 1, {}))
            return HilStatus::usage;

        auto status = HilStatus::done;
        auto command = FusCommand::start;
        arguments.SelectAt(0, command, fusCommandChoices, status);
        if (status != HilStatus::done)
            return status;

        if (auto ready = NeedChangeAllowed(); ready != HilStatus::done)
            return ready;

        if (upgrade->Information().runningFirmware != hal::RunningFirmware::firmwareUpgradeServices)
            return HilStatus::unsupported;

        bool accepted = false;
        if (command == FusCommand::remove)
            accepted = firmwareUpgradeServices.DeleteWirelessStack();
        else if (command == FusCommand::upgrade)
            accepted = firmwareUpgradeServices.Upgrade();
        else
            accepted = firmwareUpgradeServices.StartWirelessStack();

        context.response.Ok() << " accepted=" << (accepted ? "1" : "0");
        return HilStatus::done;
    }

    HilStatus CoprocessorCommands::Layout(const services::HilArguments& arguments)
    {
        if (!arguments.Shape(0, 0, {}))
            return HilStatus::usage;

        if (auto status = NeedReady(); status != HilStatus::done)
            return status;

        auto overlaps = upgrade->CheckLayout();
        auto line = context.response.Ok();
        line << " overlaps=" << static_cast<uint32_t>(overlaps.size());

        for (const auto& overlap : overlaps)
            line << " " << static_cast<uint32_t>(overlap.area) << ":" << static_cast<uint32_t>(overlap.region);

        return HilStatus::done;
    }

    HilStatus CoprocessorCommands::Begin(const services::HilArguments& arguments)
    {
        if (!arguments.Shape(2, 2, {}))
            return HilStatus::usage;

        if (auto status = NeedChangeAllowed(); status != HilStatus::done)
            return status;

        auto status = HilStatus::done;
        uint32_t slot = 0;
        uint32_t size = 0;
        arguments.NumberAt(0, slot, 0, slots.size() - 1, status);
        if (status == HilStatus::done)
            arguments.NumberAt(1, size, 1, staging->Capacity(static_cast<uint8_t>(slot)), status);

        if (status != HilStatus::done)
            return status;

        uploadRemaining = size;
        operation = pending.Start(std::chrono::milliseconds(stagingStepTimeoutMs));
        staging->Begin(static_cast<uint8_t>(slot), size, [this]()
            {
                Complete();
            });
        return HilStatus::done;
    }

    HilStatus CoprocessorCommands::Write(const services::HilArguments& arguments)
    {
        if (!arguments.Shape(1, 1, {}))
            return HilStatus::usage;

        if (auto status = NeedChangeAllowed(); status != HilStatus::done)
            return status;

        std::size_t size = 0;
        auto status = services::HilArguments::ParseHex(arguments.Positional(0), infra::MakeRange(chunk), size);
        if (status != HilStatus::done)
            return status;
        if (!uploadRemaining)
            return HilStatus::failed;
        if (size > *uploadRemaining)
            return HilStatus::range;

        *uploadRemaining -= static_cast<uint32_t>(size);
        operation = pending.Start(std::chrono::milliseconds(stagingStepTimeoutMs));
        staging->Write(infra::ConstByteRange(chunk.data(), chunk.data() + size), [this]()
            {
                Complete();
            });
        return HilStatus::done;
    }

    HilStatus CoprocessorCommands::End(const services::HilArguments& arguments)
    {
        if (!arguments.Shape(0, 0, { "crc" }) || !arguments.Has("crc"))
            return HilStatus::usage;

        if (auto status = NeedChangeAllowed(); status != HilStatus::done)
            return status;

        auto status = HilStatus::done;
        uint32_t expected = 0;
        arguments.Number("crc", expected, 0, 0xffffffff, status);
        if (status != HilStatus::done)
            return status;
        if (uploadRemaining != 0u)
            return HilStatus::failed;

        uploadRemaining = std::nullopt;
        integrity.emplace(expected);
        operation = pending.Start(std::chrono::milliseconds(stagingStepTimeoutMs));
        staging->End(*integrity, [this](hal::CoprocessorImageCheck check)
            {
                Ended(check);
            });
        return HilStatus::done;
    }

    HilStatus CoprocessorCommands::Discard(const services::HilArguments& arguments)
    {
        if (!arguments.Shape(1, 1, {}))
            return HilStatus::usage;

        if (auto status = NeedChangeAllowed(); status != HilStatus::done)
            return status;

        auto status = HilStatus::done;
        uint32_t slot = 0;
        arguments.NumberAt(0, slot, 0, slots.size() - 1, status);
        if (status != HilStatus::done)
            return status;

        uploadRemaining = std::nullopt;
        operation = pending.Start(std::chrono::milliseconds(stagingStepTimeoutMs));
        staging->Discard(static_cast<uint8_t>(slot), [this]()
            {
                Complete();
            });
        return HilStatus::done;
    }

    void CoprocessorCommands::Complete()
    {
        if (pending.Complete(operation))
            context.response.Ok();
    }

    void CoprocessorCommands::Ended(hal::CoprocessorImageCheck check)
    {
        if (!pending.Complete(operation))
            return;

        auto line = context.response.Ok();
        line << " check=" << ToText(check.error);

        if (check.error == hal::CoprocessorImageError::none)
        {
            line << " type=" << (check.footer.type == hal::CoprocessorImageType::firmwareUpgradeServices ? "fus" : "stack") << " version=";
            Print(line, check.footer.version);
            line << " migration=" << (check.footer.pairingDataMigration ? "1" : "0");
        }
    }

    HilStatus CoprocessorCommands::Erase(const services::HilArguments& arguments)
    {
        if (!arguments.Shape(2, 2, {}))
            return HilStatus::usage;

        if (auto status = NeedChangeAllowed(); status != HilStatus::done)
            return status;

        auto lastPage = upgrade->Information().secureFlashStart / FLASH_PAGE_SIZE;
        auto status = HilStatus::done;
        uint32_t page = 0;
        uint32_t count = 0;
        arguments.NumberAt(0, page, journalPage + 1, lastPage - 1, status);
        arguments.NumberAt(1, count, 1, lastPage - journalPage - 1, status);
        if (status != HilStatus::done)
            return status;
        if (page + count > lastPage)
            return HilStatus::range;

        operation = pending.Start(std::chrono::milliseconds(stagingStepTimeoutMs));
        flash->EraseSectors(page, page + count, [this]()
            {
                Complete();
            });
        return HilStatus::done;
    }

    HilStatus CoprocessorCommands::ParsePlanOptions(const services::HilArguments& arguments, hal::PlanOptions& options) const
    {
        if (!arguments.Shape(0, 0, { "downgrade" }))
            return HilStatus::usage;

        if (auto status = NeedReady(); status != HilStatus::done)
            return status;

        auto status = HilStatus::done;
        arguments.Flag("downgrade", options.allowWirelessStackDowngrade, status);
        return status;
    }

    void CoprocessorCommands::PrintPlan(services::HilResponse::Line& line, const hal::UpgradePlan& plan) const
    {
        line << " refusal=" << ToText(plan.refusal) << " steps=";

        if (plan.steps.empty())
            line << "-";

        for (const auto& step : plan.steps)
        {
            line << (&step == plan.steps.begin() ? "" : ",") << ToText(step.action) << ":" << static_cast<uint32_t>(step.slot) << ":";
            Print(line, step.target);
        }
    }

    HilStatus CoprocessorCommands::Plan(const services::HilArguments& arguments)
    {
        hal::PlanOptions options;
        if (auto status = ParsePlanOptions(arguments, options); status != HilStatus::done)
            return status;

        auto line = context.response.Ok();
        PrintPlan(line, upgrade->MakePlan(options));
        return HilStatus::done;
    }

    HilStatus CoprocessorCommands::Start(const services::HilArguments& arguments)
    {
        hal::PlanOptions options;
        if (auto status = ParsePlanOptions(arguments, options); status != HilStatus::done)
            return status;

        if (auto status = NeedChangeAllowed(); status != HilStatus::done)
            return status;

        auto plan = upgrade->MakePlan(options);
        if (plan.refusal != hal::PlanRefusal::none)
            return HilStatus::failed;

        {
            auto line = context.response.Ok();
            PrintPlan(line, plan);
        }

        ready = false;
        uploadRemaining = std::nullopt;
        upgrade->Start(plan);
        return HilStatus::done;
    }
}
