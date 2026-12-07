#include "hal_st/middlewares/coprocessor/WirelessCoprocessorUpgradeWb.hpp"
#include "infra/util/ReallyAssert.hpp"
#include <algorithm>

namespace hal
{
    namespace
    {
        bool Intersect(WirelessCoprocessorUpgradeWb::Region a, WirelessCoprocessorUpgradeWb::Region b)
        {
            return a.start < b.end && b.start < a.end;
        }

        bool IsInstall(UpgradeAction action)
        {
            return action == UpgradeAction::installFirmwareUpgradeServices || action == UpgradeAction::installWirelessStack;
        }
    }

    WirelessCoprocessorUpgradeWb::WirelessCoprocessorUpgradeWb(hal::Flash& internalFlash, uint32_t journalSector, CoprocessorImageStagingWb& staging, FirmwareUpgradeServices& firmwareUpgradeServices,
        infra::MemoryRange<const Region> applicationRegions, const infra::Function<void(Outcome)>& onOutcome, const Config& config)
        : flash(internalFlash)
        , journal(internalFlash, journalSector)
        , staging(staging)
        , firmwareUpgradeServices(firmwareUpgradeServices)
        , applicationRegions(applicationRegions)
        , onOutcome(onOutcome)
        , config(config)
    {
        really_assert(journalSector + 1 < flash.NumberOfSectors());

        readyTimer.Start(config.timing.readyTimeout, [this]()
            {
                readingAfterReadyTimeout = true;
                journal.Read([this]()
                    {
                        readingAfterReadyTimeout = false;
                        if (resumePending)
                            ContinueResume();
                        else if (journal.Active())
                            PowerCycleRequired();
                    });
            });
    }

    void WirelessCoprocessorUpgradeWb::Resume(RunningFirmware runningFirmware)
    {
        readyTimer.Cancel();
        pollTimer.Cancel();
        commandTimer.Cancel();

        this->runningFirmware = runningFirmware;
        information = firmwareUpgradeServices.ReadInformation();

        if (readingAfterReadyTimeout)
            resumePending = true;
        else
            ContinueResume();
    }

    void WirelessCoprocessorUpgradeWb::ContinueResume()
    {
        resumePending = false;
        staging.Scan([this]()
            {
                journal.Read([this]()
                    {
                        Continue();
                    });
            });
    }

    const CoprocessorInformation& WirelessCoprocessorUpgradeWb::Information() const
    {
        return information;
    }

    WirelessCoprocessorUpgradeWb::Overlaps WirelessCoprocessorUpgradeWb::CheckLayout() const
    {
        Overlaps overlaps;
        Region journalRegion{ journal.Start(), journal.End() };
        auto installArea = InstallArea();

        AddOverlaps(overlaps, Area::journal, journalRegion);
        if (installArea)
            AddOverlaps(overlaps, Area::installArea, *installArea);

        if (&staging.Flash() == &flash)
            for (uint8_t slot = 0; slot != staging.NumberOfSlots(); ++slot)
            {
                Region slotRegion{ staging.SlotStart(slot), staging.SlotEnd(slot) };
                AddOverlaps(overlaps, Area::staging, slotRegion);

                if (!overlaps.full() && (Intersect(slotRegion, journalRegion) || (installArea && Intersect(slotRegion, *installArea))))
                    overlaps.push_back({ Area::staging, Overlap::otherArea });
            }

        return overlaps;
    }

    UpgradePlan WirelessCoprocessorUpgradeWb::MakePlan(const PlanOptions& options) const
    {
        if (!CheckLayout().empty())
            return { PlanRefusal::layoutOverlap, {} };

        return MakeCoprocessorUpgradePlan(information, staging.Staged(), Limits(), options);
    }

    void WirelessCoprocessorUpgradeWb::Start(const UpgradePlan& plan)
    {
        really_assert(plan.refusal == PlanRefusal::none && !journal.Active());

        journal.Commit(plan, [this]()
            {
                Continue();
            });
    }

    InstallLimits WirelessCoprocessorUpgradeWb::Limits() const
    {
        auto top = std::min(flash.TotalSize(), config.firmwareUpgradeServicesStart);
        return { journal.End(), flash.TotalSize(), flash.SizeOfSector(flash.SectorOfAddress(journal.Start())), top - std::min(top, config.maxPairingDataSize), top };
    }

    void WirelessCoprocessorUpgradeWb::AddOverlaps(Overlaps& overlaps, Area area, Region region) const
    {
        for (std::size_t i = 0; i != applicationRegions.size() && !overlaps.full(); ++i)
            if (Intersect(region, applicationRegions[i]))
                overlaps.push_back({ area, static_cast<uint8_t>(i) });
    }

    std::optional<WirelessCoprocessorUpgradeWb::Region> WirelessCoprocessorUpgradeWb::InstallArea() const
    {
        std::optional<Region> area;
        auto limits = Limits();

        for (const auto& image : staging.Staged())
        {
            auto secureFlashStart = SecureFlashStartForInstall(information, image, limits);
            if (auto address = CoprocessorInstallAddress(image, secureFlashStart, information.firmwareUpgradeServices, limits))
            {
                Region imageArea{ *address, std::min(secureFlashStart, flash.TotalSize()) };
                area = area ? Region{ std::min(area->start, imageArea.start), std::max(area->end, imageArea.end) } : imageArea;
            }
        }

        return area;
    }

    void WirelessCoprocessorUpgradeWb::Continue()
    {
        if (!journal.Active())
        {
            Report(Result::idle, 0, UpgradeAction::startWirelessStack);
            return;
        }

        if (journal.CurrentStep() == journal.Plan().steps.size())
        {
            journal.Erase([this]()
                {
                    Report(Result::planDone, 0, UpgradeAction::startWirelessStack);
                });
            return;
        }

        ContinueStep();
    }

    void WirelessCoprocessorUpgradeWb::ContinueStep()
    {
        switch (journal.LastMark())
        {
            case CoprocessorUpgradeJournalWb::Mark::copied:
            case CoprocessorUpgradeJournalWb::Mark::resetForFirstCommand:
                Issue();
                break;
            case CoprocessorUpgradeJournalWb::Mark::servicesRequested:
                if (runningFirmware == RunningFirmware::firmwareUpgradeServices)
                    Issue();
                else
                    Retry();
                break;
            case CoprocessorUpgradeJournalWb::Mark::issued:
                if (runningFirmware == RunningFirmware::firmwareUpgradeServices && CurrentStep().action != UpgradeAction::startWirelessStack)
                    PollUntilDone();
                else
                    Confirm();
                break;
            default:
                BeginStep();
                break;
        }
    }

    void WirelessCoprocessorUpgradeWb::BeginStep()
    {
        const auto& step = CurrentStep();
        information = firmwareUpgradeServices.ReadInformation();

        if (Confirmed(step))
            Confirm();
        else if (IsInstall(step.action))
            Install(step);
        else
            Issue();
    }

    void WirelessCoprocessorUpgradeWb::Install(const UpgradeStep& step)
    {
        auto address = InstallAddress(step);
        if (!address)
        {
            Fail();
            return;
        }

        installAddress = *address;
        journal.Append(CoprocessorUpgradeJournalWb::Mark::copying, installAddress, [this]()
            {
                staging.IsCopiedTo(CurrentStep().slot, flash, installAddress, [this](bool copied)
                    {
                        if (copied)
                            Copied();
                        else
                            Copy();
                    });
            });
    }

    void WirelessCoprocessorUpgradeWb::Copy()
    {
        staging.CopyTo(CurrentStep().slot, flash, installAddress, [this](bool success)
            {
                if (success)
                    Copied();
                else
                    Retry();
            });
    }

    void WirelessCoprocessorUpgradeWb::Copied()
    {
        journal.Append(CoprocessorUpgradeJournalWb::Mark::copied, 0, [this]()
            {
                Issue();
            });
    }

    std::optional<uint32_t> WirelessCoprocessorUpgradeWb::InstallAddress(const UpgradeStep& step) const
    {
        auto staged = staging.Staged();
        auto image = std::find_if(staged.begin(), staged.end(), [&step](const StagedCoprocessorImage& image)
            {
                return image.slot == step.slot && image.footer.version == step.target;
            });

        if (image == staged.end())
            return std::nullopt;

        auto address = CoprocessorInstallAddress(*image, information.secureFlashStart, information.firmwareUpgradeServices, Limits());
        if (!address || !AreaFree(Region{ *address, *address + image->size }))
            return std::nullopt;

        return address;
    }

    bool WirelessCoprocessorUpgradeWb::AreaFree(Region area) const
    {
        Overlaps overlaps;
        AddOverlaps(overlaps, Area::installArea, area);

        if (Intersect(area, Region{ journal.Start(), journal.End() }))
            return false;

        if (&staging.Flash() == &flash)
            for (uint8_t slot = 0; slot != staging.NumberOfSlots(); ++slot)
                if (Intersect(area, Region{ staging.SlotStart(slot), staging.SlotEnd(slot) }))
                    return false;

        return overlaps.empty();
    }

    void WirelessCoprocessorUpgradeWb::Issue()
    {
        const auto& step = CurrentStep();

        if (step.action == UpgradeAction::deleteWirelessStack && information.firmwareUpgradeServicesUpgradePending)
            Fail();
        else if (runningFirmware == RunningFirmware::firmwareUpgradeServices)
            IssueCommand();
        else if (step.action == UpgradeAction::startWirelessStack)
            Confirm();
        else
            journal.Append(CoprocessorUpgradeJournalWb::Mark::servicesRequested, 0, [this]()
                {
                    firmwareUpgradeServices.RequestFirmwareUpgradeServices();
                });
    }

    void WirelessCoprocessorUpgradeWb::IssueCommand()
    {
        if (!journal.ResetForFirstCommandDone() && ReadStatus().state == FirmwareUpgradeServices::State::error)
        {
            journal.Append(CoprocessorUpgradeJournalWb::Mark::resetForFirstCommand, 0, [this]()
                {
                    firmwareUpgradeServices.ResetDevice();
                });
            return;
        }

        journal.Append(CoprocessorUpgradeJournalWb::Mark::issued, 0, [this]()
            {
                SendCommand();
            });
    }

    void WirelessCoprocessorUpgradeWb::SendCommand()
    {
        switch (CurrentStep().action)
        {
            case UpgradeAction::installFirmwareUpgradeServices:
            case UpgradeAction::installWirelessStack:
                firmwareUpgradeServices.Upgrade();
                break;
            case UpgradeAction::deleteWirelessStack:
                firmwareUpgradeServices.DeleteWirelessStack();
                break;
            case UpgradeAction::startWirelessStack:
                firmwareUpgradeServices.StartWirelessStack();
                commandTimer.Start(config.timing.commandTimeout, [this]()
                    {
                        Confirm();
                    });
                return;
        }

        PollUntilDone();
    }

    void WirelessCoprocessorUpgradeWb::PollUntilDone()
    {
        idlePolls = 0;
        commandTimer.Start(config.timing.commandTimeout, [this]()
            {
                pollTimer.Cancel();
                PowerCycleRequired();
            });
        pollTimer.Start(config.timing.statusPollInterval, [this]()
            {
                Poll();
            });
    }

    void WirelessCoprocessorUpgradeWb::Poll()
    {
        auto status = ReadStatus();

        if (status.state != FirmwareUpgradeServices::State::idle && status.state != FirmwareUpgradeServices::State::error)
        {
            idlePolls = 0;
            return;
        }

        information = firmwareUpgradeServices.ReadInformation();

        if (Confirmed(CurrentStep()))
        {
            StopPolling();
            Done();
        }
        else if (++idlePolls >= config.timing.idlePollsBeforeRetry)
        {
            StopPolling();
            Retry();
        }
    }

    FirmwareUpgradeServices::Status WirelessCoprocessorUpgradeWb::ReadStatus()
    {
        auto status = firmwareUpgradeServices.GetStatus();

        if (status.state != FirmwareUpgradeServices::State::idle)
            lastStatus = status;

        return status;
    }

    void WirelessCoprocessorUpgradeWb::StopPolling()
    {
        pollTimer.Cancel();
        commandTimer.Cancel();
    }

    void WirelessCoprocessorUpgradeWb::Confirm()
    {
        information = firmwareUpgradeServices.ReadInformation();

        if (Confirmed(CurrentStep()))
            Done();
        else
            Retry();
    }

    void WirelessCoprocessorUpgradeWb::Done()
    {
        auto index = journal.CurrentStep();
        auto action = CurrentStep().action;
        journal.Append(CoprocessorUpgradeJournalWb::Mark::done, 0, [this, index, action]()
            {
                Report(Result::stepDone, index, action);
                Continue();
            });
    }

    bool WirelessCoprocessorUpgradeWb::Confirmed(const UpgradeStep& step) const
    {
        switch (step.action)
        {
            case UpgradeAction::installFirmwareUpgradeServices:
                return step.target <= information.firmwareUpgradeServices && !information.firmwareUpgradeServicesUpgradePending;
            case UpgradeAction::deleteWirelessStack:
                return !information.wirelessStack;
            case UpgradeAction::installWirelessStack:
                return information.wirelessStack == step.target;
            case UpgradeAction::startWirelessStack:
                return runningFirmware == RunningFirmware::wirelessStack && information.wirelessStack == step.target;
        }

        return false;
    }

    void WirelessCoprocessorUpgradeWb::Retry()
    {
        information = firmwareUpgradeServices.ReadInformation();

        if (SecureAreaNotReleased(information, Limits()))
        {
            Stop(Result::secureAreaNotReleased);
            return;
        }

        if (journal.Retries() >= config.maxRetries)
        {
            Fail();
            return;
        }

        journal.Append(CoprocessorUpgradeJournalWb::Mark::retry, journal.Retries() + 1u, [this]()
            {
                BeginStep();
            });
    }

    void WirelessCoprocessorUpgradeWb::Fail()
    {
        Stop(Result::stepFailed);
    }

    void WirelessCoprocessorUpgradeWb::Stop(Result result)
    {
        auto index = journal.CurrentStep();
        auto action = CurrentStep().action;

        journal.Erase([this, result, index, action]()
            {
                Report(result, index, action);
            });
    }

    void WirelessCoprocessorUpgradeWb::PowerCycleRequired()
    {
        Report(Result::powerCycleRequired, journal.CurrentStep(), journal.Active() && journal.CurrentStep() < journal.Plan().steps.size() ? CurrentStep().action : UpgradeAction::startWirelessStack);
    }

    const UpgradeStep& WirelessCoprocessorUpgradeWb::CurrentStep() const
    {
        return journal.Plan().steps[journal.CurrentStep()];
    }

    void WirelessCoprocessorUpgradeWb::Report(Result result, uint8_t step, UpgradeAction action)
    {
        if (onOutcome)
            onOutcome(Outcome{ result, step, action, information, lastStatus });
    }
}
