#include "hal_st/stm32fxxx/PwmStm.hpp"
#include "infra/util/ReallyAssert.hpp"
#include <algorithm>
#include <array>
#include <cstdint>

#if defined(HAS_PERIPHERAL_TIMER)

namespace
{
    constexpr std::array channelPinConfigs{
        hal::PinConfigTypeStm::timerChannel1,
        hal::PinConfigTypeStm::timerChannel2,
        hal::PinConfigTypeStm::timerChannel3,
        hal::PinConfigTypeStm::timerChannel4
    };

    constexpr std::array complementaryChannelPinConfigs{
        hal::PinConfigTypeStm::timerChannel1N,
        hal::PinConfigTypeStm::timerChannel2N,
        hal::PinConfigTypeStm::timerChannel3N
    };

    constexpr std::array timerChannels{
        TIM_CHANNEL_1,
        TIM_CHANNEL_2,
        TIM_CHANNEL_3,
        TIM_CHANNEL_4
    };

    constexpr uint32_t maximumDeadTimeTicks = 1008;
    constexpr uint32_t maximumBreakFilter = 15;

    uint8_t VerifiedTimerIndex(uint8_t oneBasedIndex)
    {
        really_assert(oneBasedIndex >= 1 && oneBasedIndex <= hal::peripheralTimer.size());
        return oneBasedIndex - 1;
    }

    hal::PinConfigTypeStm ChannelPinConfig(uint8_t zeroBasedChannel)
    {
        really_assert(zeroBasedChannel < channelPinConfigs.size());
        return channelPinConfigs[zeroBasedChannel];
    }

    hal::PinConfigTypeStm ComplementaryChannelPinConfig(uint8_t zeroBasedChannel)
    {
        really_assert(zeroBasedChannel < complementaryChannelPinConfigs.size());
        return complementaryChannelPinConfigs[zeroBasedChannel];
    }

    uint32_t TimerChannel(uint8_t zeroBasedChannel)
    {
        really_assert(zeroBasedChannel < timerChannels.size());
        return timerChannels[zeroBasedChannel];
    }

    uint32_t ClockDivisionFactor(uint32_t clockDivision)
    {
        if (clockDivision == TIM_CLOCKDIVISION_DIV2)
            return 2;
        if (clockDivision == TIM_CLOCKDIVISION_DIV4)
            return 4;
        return 1;
    }

    constexpr uint32_t DivideRoundingUp(uint64_t numerator, uint64_t denominator)
    {
        return static_cast<uint32_t>((numerator + denominator - 1) / denominator);
    }

    bool IsCenterAligned(uint32_t counterMode)
    {
        return counterMode == TIM_COUNTERMODE_CENTERALIGNED1 || counterMode == TIM_COUNTERMODE_CENTERALIGNED2 || counterMode == TIM_COUNTERMODE_CENTERALIGNED3;
    }

    bool IsOnApb2(const TIM_TypeDef* instance)
    {
#if defined(TIM1)
        if (instance == TIM1)
            return true;
#endif
#if defined(TIM8)
        if (instance == TIM8)
            return true;
#endif
#if defined(TIM9)
        if (instance == TIM9)
            return true;
#endif
#if defined(TIM10)
        if (instance == TIM10)
            return true;
#endif
#if defined(TIM11)
        if (instance == TIM11)
            return true;
#endif
#if defined(TIM15)
        if (instance == TIM15)
            return true;
#endif
#if defined(TIM16)
        if (instance == TIM16)
            return true;
#endif
#if defined(TIM17)
        if (instance == TIM17)
            return true;
#endif
#if defined(TIM20)
        if (instance == TIM20)
            return true;
#endif
        static_cast<void>(instance);
        return false;
    }

    bool HasBreakInput2([[maybe_unused]] const TIM_TypeDef* instance)
    {
#if defined(TIM_BDTR_BK2E)
        return IS_TIM_BKIN2_INSTANCE(instance);
#else
        return false;
#endif
    }

#if defined(TIM_BREAKINPUTSOURCE_BKIN)
    using BreakPeripheral = hal::PwmStmBase::BreakSource::Peripheral;

    constexpr uint8_t comparatorsWithBreakPolarity = 4;

    // Not the size of peripheralComp: only the G4 pin data describes the comparators.
#if defined(COMP7)
    constexpr std::size_t numberOfComparators = 7;
#elif defined(COMP4)
    constexpr std::size_t numberOfComparators = 4;
#elif defined(COMP3)
    constexpr std::size_t numberOfComparators = 3;
#elif defined(COMP2)
    constexpr std::size_t numberOfComparators = 2;
#elif defined(COMP1)
    constexpr std::size_t numberOfComparators = 1;
#else
    constexpr std::size_t numberOfComparators = 0;
#endif

    std::size_t NumberOfBreakSources(BreakPeripheral peripheral)
    {
        if (peripheral == BreakPeripheral::comparator)
            return numberOfComparators;
#if defined(TIM_BREAKINPUTSOURCE_DFSDM1) && defined(DFSDM1_Channel0)
        if (peripheral == BreakPeripheral::digitalFilter)
            return 1;
#endif
        return 0;
    }

    uint32_t HalBreakSource(BreakPeripheral peripheral, [[maybe_unused]] std::size_t oneBasedIndex)
    {
#if defined(TIM_BREAKINPUTSOURCE_COMP1)
        if (peripheral == BreakPeripheral::comparator)
            return TIM_BREAKINPUTSOURCE_COMP1 << (oneBasedIndex - 1);
#endif
#if defined(TIM_BREAKINPUTSOURCE_DFSDM1)
        if (peripheral == BreakPeripheral::digitalFilter)
            return TIM_BREAKINPUTSOURCE_DFSDM1;
#endif
        static_cast<void>(peripheral);
        return 0;
    }

    bool HasBreakPolarity(const hal::PwmStmBase::BreakSource& source)
    {
        return source.peripheral == BreakPeripheral::comparator && source.oneBasedIndex <= comparatorsWithBreakPolarity;
    }
#endif

    // F4/F7/H5 can select TIMPRE, under which the kernel clock reaches HCLK for APB
    // divisions up to four instead of the usual twice-PCLK.
    bool TimerPrescalerSelected()
    {
#if defined(RCC_DCKCFGR_TIMPRE)
        return (RCC->DCKCFGR & RCC_DCKCFGR_TIMPRE) != 0;
#elif defined(RCC_DCKCFGR1_TIMPRE)
        return (RCC->DCKCFGR1 & RCC_DCKCFGR1_TIMPRE) != 0;
#elif defined(RCC_CFGR1_TIMPRE)
        return (RCC->CFGR1 & RCC_CFGR1_TIMPRE) != 0;
#else
        return false;
#endif
    }
}

namespace hal
{
    uint8_t PwmStmBase::EncodeDeadTime(std::chrono::nanoseconds deadTime, uint32_t timerClockFrequency, uint32_t clockDivision)
    {
        if (deadTime.count() <= 0 || timerClockFrequency == 0)
            return 0;

        const auto deadTimeClock = timerClockFrequency / ClockDivisionFactor(clockDivision);
        if (deadTimeClock == 0)
            return 0;

        // Range-checked before multiplying: the product would otherwise overflow and wrap a
        // very long request into a dangerously short dead-time.
        if (static_cast<uint64_t>(deadTime.count()) > static_cast<uint64_t>(maximumDeadTimeTicks) * 1'000'000'000ull / deadTimeClock)
            return 0xff;

        const auto ticks = DivideRoundingUp(static_cast<uint64_t>(deadTime.count()) * deadTimeClock, 1'000'000'000ull);

        if (ticks <= 127)
            return static_cast<uint8_t>(ticks);

        if (ticks <= 254)
            return static_cast<uint8_t>(0x80u | (DivideRoundingUp(ticks, 2) - 64));

        if (ticks <= 504)
            return static_cast<uint8_t>(0xc0u | (DivideRoundingUp(ticks, 8) - 32));

        if (ticks <= maximumDeadTimeTicks)
            return static_cast<uint8_t>(0xe0u | (DivideRoundingUp(ticks, 16) - 32));

        return 0xff;
    }

    std::chrono::nanoseconds PwmStmBase::DecodeDeadTime(uint8_t deadTimeGenerator, uint32_t timerClockFrequency, uint32_t clockDivision)
    {
        if (timerClockFrequency == 0)
            return std::chrono::nanoseconds{ 0 };

        const auto deadTimeClock = timerClockFrequency / ClockDivisionFactor(clockDivision);
        if (deadTimeClock == 0)
            return std::chrono::nanoseconds{ 0 };

        uint32_t ticks = 0;

        if ((deadTimeGenerator & 0x80u) == 0)
            ticks = deadTimeGenerator;
        else if ((deadTimeGenerator & 0xc0u) == 0x80u)
            ticks = (64 + (deadTimeGenerator & 0x3fu)) * 2;
        else if ((deadTimeGenerator & 0xe0u) == 0xc0u)
            ticks = (32 + (deadTimeGenerator & 0x1fu)) * 8;
        else
            ticks = (32 + (deadTimeGenerator & 0x1fu)) * 16;

        return std::chrono::nanoseconds{ static_cast<int64_t>(static_cast<uint64_t>(ticks) * 1'000'000'000ull / deadTimeClock) };
    }

    PwmStmBase::Channel::Channel(uint8_t timerOneBasedIndex, const ChannelConfig& config)
        : index(config.channel - 1)
        , complementary(&config.complementaryPin != &dummyPinStm)
        , pin(config.pin, ChannelPinConfig(config.channel - 1), timerOneBasedIndex)
    {
        if (complementary)
            complementaryPin.emplace(config.complementaryPin, ComplementaryChannelPinConfig(config.channel - 1), timerOneBasedIndex);
    }

    PwmStmBase::PwmStmBase(uint8_t timerOneBasedIndex, infra::MemoryRange<const ChannelConfig> channelConfigs, GpioPinStm& breakPinToUse, GpioPinStm& breakPin2ToUse, const Config& config)
        : timerIndex(VerifiedTimerIndex(timerOneBasedIndex))
        , config(config)
    {
        really_assert(!channelConfigs.empty() && channelConfigs.size() <= maxChannels);

        auto instance = peripheralTimer[timerIndex];

        for (const auto& channelConfig : channelConfigs)
        {
            really_assert(channelConfig.channel >= 1 && channelConfig.channel <= maxChannels);
            really_assert(IS_TIM_CCX_INSTANCE(instance, TimerChannel(channelConfig.channel - 1)));
            really_assert(&channelConfig.complementaryPin == &dummyPinStm || IS_TIM_CCXN_INSTANCE(instance, TimerChannel(channelConfig.channel - 1)));

            idleStateRequested = idleStateRequested || channelConfig.idleStateHigh || channelConfig.complementaryIdleStateHigh;

            channels.emplace_back(timerOneBasedIndex, channelConfig);
        }

        ClaimBreakPins(timerOneBasedIndex, breakPinToUse, breakPin2ToUse);

        really_assert(config.alignment == Alignment::edgeAligned || IS_TIM_COUNTER_MODE_SELECT_INSTANCE(instance));

        offStateControl = config.deadTime || config.breakInput || config.breakInput2 || idleStateRequested;
        really_assert(!offStateControl || IS_TIM_BREAK_INSTANCE(instance));
        really_assert(!config.breakInput2 || HasBreakInput2(instance));

        EnableClockTimer(timerIndex);
        handle.Instance = instance;

        ConfigureTimeBase();

        // Neither HAL_TIM_PWM_Init nor HAL_TIM_PWM_DeInit touches CR2.MMS, so an earlier
        // user's trigger output would otherwise keep firing.
        if (config.triggerOutput || IS_TIM_MASTER_INSTANCE(instance))
            ConfigureTriggerOutput();

        for (std::size_t i = 0; i != channels.size(); ++i)
            ConfigureChannel(channels[i], channelConfigs[i]);

        // Neither HAL_TIM_PWM_DeInit nor gating the clock resets BDTR or the break input
        // sources, so they are rewritten even when nothing is requested.
        if (IS_TIM_BREAK_INSTANCE(instance))
            ConfigureBreakAndDeadTime();

        ForgetBreakSources();
    }

    PwmStmBase::~PwmStmBase()
    {
        StopImpl();
        DisableOutputs();
        HAL_TIM_PWM_DeInit(&handle);
        DisableClockTimer(timerIndex);
    }

    void PwmStmBase::ClaimBreakPins(uint8_t timerOneBasedIndex, GpioPinStm& breakPinToUse, GpioPinStm& breakPin2ToUse)
    {
        if (&breakPinToUse != &dummyPinStm)
        {
            really_assert(config.breakInput);
            breakPin.emplace(breakPinToUse, PinConfigTypeStm::timerBreak, timerOneBasedIndex);
        }

        if (&breakPin2ToUse != &dummyPinStm)
        {
            really_assert(config.breakInput2);
            breakPin2.emplace(breakPin2ToUse, PinConfigTypeStm::timerBreak2, timerOneBasedIndex);
        }
    }

    void PwmStmBase::ConfigureTimeBase()
    {
        handle.Init.Prescaler = config.prescaler;
        handle.Init.CounterMode = TIM_COUNTERMODE_UP;
        // The shortest period HAL_TIM_PWM_Init accepts; StartImpl loads the real one.
        handle.Init.Period = 1;
        handle.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
        handle.Init.AutoReloadPreload = config.preloadEnabled ? TIM_AUTORELOAD_PRELOAD_ENABLE : TIM_AUTORELOAD_PRELOAD_DISABLE;
        handle.Init.RepetitionCounter = 0;

        auto result = HAL_TIM_PWM_Init(&handle);
        really_assert(result == HAL_OK);

        // HAL_TIM_PWM_Init leaves SMCR alone, so a timer left in encoder mode would stay
        // clocked from its input pins.
        TIM_ClockConfigTypeDef clockSource{};
        clockSource.ClockSource = TIM_CLOCKSOURCE_INTERNAL;
        result = HAL_TIM_ConfigClockSource(&handle, &clockSource);
        really_assert(result == HAL_OK);

        // CR1.DIR ignores writes while centre-aligned or in encoder mode, either of which an
        // earlier user may have left, so the direction is only written once CMS and SMS are
        // cleared by the two calls above.
        handle.Init.CounterMode = static_cast<uint32_t>(config.alignment);
        result = HAL_TIM_PWM_Init(&handle);
        really_assert(result == HAL_OK);

        // Zero marks the base frequency as not set yet.
        handle.Init.Period = 0;
    }

    void PwmStmBase::ConfigureTriggerOutput()
    {
        TIM_MasterConfigTypeDef master{};
        master.MasterOutputTrigger = static_cast<uint32_t>(config.triggerOutput.value_or(TriggerOutput::reset));
        master.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;

        auto result = HAL_TIMEx_MasterConfigSynchronization(&handle, &master);
        really_assert(result == HAL_OK);
    }

    void PwmStmBase::ConfigureChannel(const Channel& channel, const ChannelConfig& channelConfig)
    {
        TIM_OC_InitTypeDef init{};
        init.OCMode = TIM_OCMODE_PWM1;
        init.Pulse = 0;
        init.OCPolarity = channelConfig.inverted ? TIM_OCPOLARITY_LOW : TIM_OCPOLARITY_HIGH;
        init.OCNPolarity = channelConfig.complementaryInverted ? TIM_OCNPOLARITY_LOW : TIM_OCNPOLARITY_HIGH;
        init.OCFastMode = TIM_OCFAST_DISABLE;
        init.OCIdleState = channelConfig.idleStateHigh ? TIM_OCIDLESTATE_SET : TIM_OCIDLESTATE_RESET;
        init.OCNIdleState = channelConfig.complementaryIdleStateHigh ? TIM_OCNIDLESTATE_SET : TIM_OCNIDLESTATE_RESET;

        auto result = HAL_TIM_PWM_ConfigChannel(&handle, &init, TimerChannel(channel.index));
        really_assert(result == HAL_OK);

        // HAL_TIM_PWM_ConfigChannel enables compare preload unconditionally, so honouring
        // preloadEnabled means undoing it here.
        if (config.preloadEnabled)
            __HAL_TIM_ENABLE_OCxPRELOAD(&handle, TimerChannel(channel.index));
        else
            __HAL_TIM_DISABLE_OCxPRELOAD(&handle, TimerChannel(channel.index));
    }

    void PwmStmBase::ConfigureBreakAndDeadTime()
    {
        TIM_BreakDeadTimeConfigTypeDef disarmed{};
        auto result = HAL_TIMEx_ConfigBreakDeadTime(&handle, &disarmed);
        really_assert(result == HAL_OK);

        // Before the break is armed: a source at its inactive level would otherwise latch the
        // break flag until its polarity is set.
        ConfigureBreakSources();

        TIM_BreakDeadTimeConfigTypeDef init{};

        // The LOCK bits are write-once until reset; any other level would freeze BDTR for
        // every later construction on this timer.
        init.LockLevel = TIM_LOCKLEVEL_OFF;

        // The idle levels only reach the pins while the timer keeps controlling them after
        // MOE clears, which is what the off-state selections enable. Break input 2 needs them to act at all.
        init.OffStateRunMode = offStateControl ? TIM_OSSR_ENABLE : TIM_OSSR_DISABLE;
        init.OffStateIDLEMode = offStateControl ? TIM_OSSI_ENABLE : TIM_OSSI_DISABLE;
        init.DeadTime = config.deadTime ? EncodeDeadTime(config.deadTime->duration, TimerClockFrequency(), handle.Init.ClockDivision) : 0;
        AddBreakInputs(init);

        result = HAL_TIMEx_ConfigBreakDeadTime(&handle, &init);
        really_assert(result == HAL_OK);
    }

    void PwmStmBase::AddBreakInputs(TIM_BreakDeadTimeConfigTypeDef& init) const
    {
        // Without a break input, automatic output enable would set MOE behind Start's back.
        if (config.automaticOutputEnable && (config.breakInput || config.breakInput2))
            init.AutomaticOutput = TIM_AUTOMATICOUTPUT_ENABLE;

        // A disabled source reads low and any source at the break input's active level breaks, so
        // with a source selection the break input is active high and each source inverts its own level.
        const auto activeHigh = [this](const BreakInput& input)
        {
            return HasBreakSourceSelection() || input.activeHigh;
        };

        if (config.breakInput)
        {
            init.BreakState = TIM_BREAK_ENABLE;
            init.BreakPolarity = activeHigh(*config.breakInput) ? TIM_BREAKPOLARITY_HIGH : TIM_BREAKPOLARITY_LOW;
            init.BreakFilter = std::min<uint32_t>(config.breakInput->filter, maximumBreakFilter);
        }

#if defined(TIM_BDTR_BK2E)
        if (config.breakInput2)
        {
            init.Break2State = TIM_BREAK2_ENABLE;
            init.Break2Polarity = activeHigh(*config.breakInput2) ? TIM_BREAK2POLARITY_HIGH : TIM_BREAK2POLARITY_LOW;
            init.Break2Filter = std::min<uint32_t>(config.breakInput2->filter, maximumBreakFilter);
        }
#endif
    }

    bool PwmStmBase::HasBreakSourceSelection() const
    {
#if defined(TIM_BREAKINPUTSOURCE_BKIN)
        // Not IS_TIM_BREAKSOURCE_INSTANCE: on H7 it leaves out TIM15 to TIM17, which have the selection in AF1.
        return IS_TIM_BREAK_INSTANCE(handle.Instance);
#else
        return false;
#endif
    }

    void PwmStmBase::ForgetBreakSources()
    {
        // They refer to the caller's storage, which only has to outlive the construction.
        if (config.breakInput)
            config.breakInput->sources = {};
        if (config.breakInput2)
            config.breakInput2->sources = {};
    }

    void PwmStmBase::ConfigureBreakSources()
    {
        if (!HasBreakSourceSelection())
        {
            really_assert(!config.breakInput || config.breakInput->sources.empty());
            really_assert(!config.breakInput2 || config.breakInput2->sources.empty());
            return;
        }

#if defined(TIM_BREAKINPUTSOURCE_BKIN)
        ConfigureBreakSources(TIM_BREAKINPUT_BRK, config.breakInput, breakPin.has_value());

        if (HasBreakInput2(handle.Instance))
            ConfigureBreakSources(TIM_BREAKINPUT_BRK2, config.breakInput2, breakPin2.has_value());
#endif
    }

    void PwmStmBase::ConfigureBreakSources([[maybe_unused]] uint32_t line, [[maybe_unused]] const std::optional<BreakInput>& input, [[maybe_unused]] bool hasPin)
    {
#if defined(TIM_BREAKINPUTSOURCE_BKIN)
        const auto sources = input ? input->sources : infra::MemoryRange<const BreakSource>();

        // Without any other source the pin stays selected, as out of reset.
        ConfigureBreakSource(line, TIM_BREAKINPUTSOURCE_BKIN, hasPin || sources.empty(), !input || input->activeHigh);

        for (auto peripheral : { BreakPeripheral::comparator, BreakPeripheral::digitalFilter })
            for (std::size_t index = 1; index <= NumberOfBreakSources(peripheral); ++index)
                ConfigureBreakSource(line, HalBreakSource(peripheral, index), false, true);

        uint32_t selected = 0;
        for (const auto& source : sources)
        {
            really_assert(source.oneBasedIndex >= 1 && source.oneBasedIndex <= NumberOfBreakSources(source.peripheral));
            really_assert(source.activeHigh || HasBreakPolarity(source));

            // A second entry for a source would replace the active level of the first.
            const auto halSource = HalBreakSource(source.peripheral, source.oneBasedIndex);
            really_assert((selected & halSource) == 0);
            selected |= halSource;

            ConfigureBreakSource(line, halSource, true, source.activeHigh);
        }
#endif
    }

    void PwmStmBase::ConfigureBreakSource([[maybe_unused]] uint32_t line, [[maybe_unused]] uint32_t source, [[maybe_unused]] bool enable, [[maybe_unused]] bool activeHigh)
    {
#if defined(TIM_BREAKINPUTSOURCE_BKIN)
        TIMEx_BreakInputConfigTypeDef input{};
        input.Source = source;
        input.Enable = enable ? TIM_BREAKINPUTSOURCE_ENABLE : TIM_BREAKINPUTSOURCE_DISABLE;
        input.Polarity = activeHigh ? TIM_BREAKINPUTSOURCE_POLARITY_HIGH : TIM_BREAKINPUTSOURCE_POLARITY_LOW;

        auto result = HAL_TIMEx_ConfigBreakInput(&handle, line, &input);
        really_assert(result == HAL_OK);
#endif
    }

    uint32_t PwmStmBase::TimerClockFrequency() const
    {
        const auto hclk = HAL_RCC_GetHCLKFreq();
        const auto peripheralClock = IsOnApb2(handle.Instance) ? HAL_RCC_GetPCLK2Freq() : HAL_RCC_GetPCLK1Freq();

        if (peripheralClock == 0)
            return hclk;

        const auto apbDivider = hclk / peripheralClock;

        if (TimerPrescalerSelected())
            return apbDivider <= 4 ? hclk : peripheralClock * 4;

        return apbDivider == 1 ? peripheralClock : peripheralClock * 2;
    }

    uint32_t PwmStmBase::MaximumCompare() const
    {
        return IS_TIM_32B_COUNTER_INSTANCE(handle.Instance) ? 0xffffffffu : 0xffffu;
    }

    void PwmStmBase::SetBaseFrequencyImpl(Hertz baseFrequency)
    {
        really_assert(baseFrequency.Value() != 0);

        const auto counterClock = TimerClockFrequency() / (static_cast<uint32_t>(config.prescaler) + 1);
        const auto ticksPerPeriod = counterClock / baseFrequency.Value();

        // A centre-aligned counter runs 0..ARR..0, a period of 2 x ARR ticks instead of ARR + 1.
        const auto centerAligned = IsCenterAligned(handle.Init.CounterMode);
        really_assert(ticksPerPeriod >= (centerAligned ? 4u : 2u));
        const auto autoReload = centerAligned ? ticksPerPeriod / 2 : ticksPerPeriod - 1;
        really_assert(autoReload <= MaximumCompare());

        handle.Init.Period = autoReload;
        __HAL_TIM_SET_AUTORELOAD(&handle, handle.Init.Period);

        const auto scale = Scale();
        for (auto& channel : channels)
            SetDutyCycle(channel, channel.dutyCycle, scale);
    }

    PwmStmBase::CompareScale PwmStmBase::Scale() const
    {
        really_assert(handle.Init.Period != 0);

        // Centre-aligned PWM is active for 2 x CCR of the 2 x ARR ticks, so ARR is the full
        // scale there; edge-aligned it is ARR + 1, where CCR > ARR holds the output active.
        const auto period = static_cast<uint64_t>(handle.Init.Period) + (IsCenterAligned(handle.Init.CounterMode) ? 0 : 1);

        return { period, MaximumCompare(), handle.Init.CounterMode == TIM_COUNTERMODE_DOWN };
    }

    [[gnu::always_inline]] inline void PwmStmBase::SetDutyCycle(Channel& channel, DutyCycle dutyCycle, const CompareScale& scale)
    {
        really_assert(dutyCycle.IsValid());

        channel.dutyCycle = dutyCycle;

        auto counts = dutyCycle.ToCounts(scale.period);

        // Counting down, PWM mode 1 is active while CNT <= CCR, one tick more than CCR.
        if (scale.countsDown && counts != 0)
            --counts;

        // Clamped rather than taken modulo: at the widest period the full-duty value is one
        // past what the compare register holds, and would otherwise wrap to no output at all.
        const auto compare = std::min<uint64_t>(counts, scale.maximum);

        __HAL_TIM_SET_COMPARE(&handle, TimerChannel(channel.index), static_cast<uint32_t>(compare));
    }

    void PwmStmBase::StartImpl(infra::MemoryRange<const DutyCycle> dutyCycles)
    {
        really_assert(dutyCycles.size() == channels.size());

        const auto scale = Scale();
        for (std::size_t i = 0; i != channels.size(); ++i)
            SetDutyCycle(channels[i], dutyCycles[i], scale);

        if (started)
        {
            // A break event clears MOE behind the driver's back, so re-arming it here is what
            // makes recovery through Start() work when automatic output enable is off.
            if (IS_TIM_BREAK_INSTANCE(handle.Instance))
                __HAL_TIM_MOE_ENABLE(&handle);

            return;
        }

        // With preload the counter would otherwise start on the placeholder period and the
        // compare values latched at init, possibly a previous construction's last duty.
        auto result = HAL_TIM_GenerateEvent(&handle, TIM_EVENTSOURCE_UPDATE);
        really_assert(result == HAL_OK);

        if (outputsEnabled)
        {
            __HAL_TIM_MOE_ENABLE(&handle);
            __HAL_TIM_ENABLE(&handle);
        }
        else
        {
            for (const auto& channel : channels)
            {
                result = HAL_TIM_PWM_Start(&handle, TimerChannel(channel.index));
                really_assert(result == HAL_OK);

                if (channel.complementary)
                {
                    result = HAL_TIMEx_PWMN_Start(&handle, TimerChannel(channel.index));
                    really_assert(result == HAL_OK);
                }
            }

            outputsEnabled = true;
        }

        started = true;
    }

    void PwmStmBase::StopImpl()
    {
        if (!started)
            return;

        started = false;

        if (offStateControl)
        {
            handle.Instance->CR1 &= ~TIM_CR1_CEN;
            __HAL_TIM_MOE_DISABLE_UNCONDITIONALLY(&handle);
            return;
        }

        DisableOutputs();
    }

    void PwmStmBase::DisableOutputs()
    {
        if (!outputsEnabled)
            return;

        for (const auto& channel : channels)
        {
            if (channel.complementary)
            {
                auto result = HAL_TIMEx_PWMN_Stop(&handle, TimerChannel(channel.index));
                really_assert(result == HAL_OK);
            }

            auto result = HAL_TIM_PWM_Stop(&handle, TimerChannel(channel.index));
            really_assert(result == HAL_OK);
        }

        outputsEnabled = false;
    }

    PwmStm::PwmStm(uint8_t timerOneBasedIndex, infra::MemoryRange<const ChannelConfig> channels, const Config& config)
        : PwmStmBase(timerOneBasedIndex, channels, dummyPinStm, dummyPinStm, config)
    {}

    PwmStm::PwmStm(uint8_t timerOneBasedIndex, infra::MemoryRange<const ChannelConfig> channels, GpioPinStm& breakPin, const Config& config)
        : PwmStmBase(timerOneBasedIndex, channels, breakPin, dummyPinStm, config)
    {}

    PwmStm::PwmStm(uint8_t timerOneBasedIndex, infra::MemoryRange<const ChannelConfig> channels, GpioPinStm& breakPin, GpioPinStm& breakPin2, const Config& config)
        : PwmStmBase(timerOneBasedIndex, channels, breakPin, breakPin2, config)
    {}

    void PwmStm::SetBaseFrequency(Hertz baseFrequency)
    {
        SetBaseFrequencyImpl(baseFrequency);
    }

    void PwmStm::Start(DutyCycle globalDutyCycle)
    {
        const std::array dutyCycles{ globalDutyCycle };
        StartImpl(dutyCycles);
    }

    void PwmStm::Start(DutyCycle dutyCycle1, DutyCycle dutyCycle2)
    {
        const std::array dutyCycles{ dutyCycle1, dutyCycle2 };
        StartImpl(dutyCycles);
    }

    void PwmStm::Start(DutyCycle dutyCycle1, DutyCycle dutyCycle2, DutyCycle dutyCycle3)
    {
        const std::array dutyCycles{ dutyCycle1, dutyCycle2, dutyCycle3 };
        StartImpl(dutyCycles);
    }

    void PwmStm::Start(DutyCycle dutyCycle1, DutyCycle dutyCycle2, DutyCycle dutyCycle3, DutyCycle dutyCycle4)
    {
        const std::array dutyCycles{ dutyCycle1, dutyCycle2, dutyCycle3, dutyCycle4 };
        StartImpl(dutyCycles);
    }

    void PwmStm::Stop()
    {
        StopImpl();
    }
}

#endif
