#pragma once

#include "generated/stm32fxxx/PeripheralTable.hpp"
#include "hal/interfaces/Pwm.hpp"
#include "hal_st/stm32fxxx/GpioStm.hpp"
#include "infra/util/BoundedVector.hpp"
#include "infra/util/MemoryRange.hpp"
#include <chrono>
#include <cstdint>
#include <optional>
#include DEVICE_HEADER

#if defined(HAS_PERIPHERAL_TIMER)

namespace hal
{
    class PwmStmBase
    {
    public:
        enum class Alignment : uint32_t
        {
            edgeAligned = TIM_COUNTERMODE_UP,
            // Cannot reach 0 %: counting down, the output is active for at least one tick per period.
            edgeAlignedDownCounting = TIM_COUNTERMODE_DOWN,
            centerAlignedDownCounting = TIM_COUNTERMODE_CENTERALIGNED1,
            centerAlignedUpCounting = TIM_COUNTERMODE_CENTERALIGNED2,
            centerAlignedBothCounting = TIM_COUNTERMODE_CENTERALIGNED3,
        };

        // The compareChannelN sources fire at that channel's compare match, placing an ADC
        // conversion at a chosen point in the period. AdcTimerTriggeredBase consumes TRGO.
        enum class TriggerOutput : uint32_t
        {
            reset = TIM_TRGO_RESET,
            enable = TIM_TRGO_ENABLE,
            update = TIM_TRGO_UPDATE,
            comparePulse = TIM_TRGO_OC1,
            compareChannel1 = TIM_TRGO_OC1REF,
            compareChannel2 = TIM_TRGO_OC2REF,
            compareChannel3 = TIM_TRGO_OC3REF,
            compareChannel4 = TIM_TRGO_OC4REF,
        };

        struct DeadTime
        {
            constexpr DeadTime()
            {}

            // STM32 applies one dead-time generator to both edges, so a single duration is
            // all BDTR.DTG can express. Durations beyond its range saturate at the longest
            // it can encode, which is shorter than requested.
            std::chrono::nanoseconds duration{ 0 };
        };

        // An on-chip signal that breaks the timer without a pin.
        struct BreakSource
        {
            enum class Peripheral : uint8_t
            {
                comparator,
                digitalFilter,
            };

            Peripheral peripheral{ Peripheral::comparator };
            uint8_t oneBasedIndex{ 1 };

            // Only comparators 1 to 4 can break on a low level; invert the output of another one in the comparator itself.
            bool activeHigh{ true };
        };

        struct BreakInput
        {
            BreakInput()
            {}

            // The active level of the break pin; each internal source has its own.
            bool activeHigh{ false };

            uint8_t filter{ 0 };

            // Any active source breaks, as does the break pin. Each source at most once. Only read during construction.
            infra::MemoryRange<const BreakSource> sources;
        };

        struct Config
        {
            constexpr Config()
            {}

            Alignment alignment{ Alignment::edgeAligned };
            uint16_t prescaler{ 0 };

            // Buffers period and compare, so a duty cycle written mid-period takes effect at
            // the next update event rather than producing a runt pulse.
            bool preloadEnabled{ true };

            std::optional<TriggerOutput> triggerOutput;
            std::optional<DeadTime> deadTime;
            std::optional<BreakInput> breakInput;

            // An independent break input with its own flag, on the instances that have one.
            std::optional<BreakInput> breakInput2;

            // When clear, recovery needs an explicit Start(), so a fault cannot silently
            // re-energise the bridges. The timer has one setting for both break inputs.
            bool automaticOutputEnable{ false };
        };

        struct ChannelConfig
        {
            uint8_t channel{ 1 };

            GpioPinStm& pin;
            GpioPinStm& complementaryPin{ dummyPinStm };

            bool inverted{ false };
            bool complementaryInverted{ false };

            // Reached when the outputs are disabled, which requires a break-capable instance.
            bool idleStateHigh{ false };
            bool complementaryIdleStateHigh{ false };
        };

        static constexpr std::size_t maxChannels = 4;

        // Rounds up: a dead-time shorter than requested shoots through the bridge.
        static uint8_t EncodeDeadTime(std::chrono::nanoseconds deadTime, uint32_t timerClockFrequency, uint32_t clockDivision = TIM_CLOCKDIVISION_DIV1);
        static std::chrono::nanoseconds DecodeDeadTime(uint8_t deadTimeGenerator, uint32_t timerClockFrequency, uint32_t clockDivision = TIM_CLOCKDIVISION_DIV1);

    protected:
        PwmStmBase(uint8_t timerOneBasedIndex, infra::MemoryRange<const ChannelConfig> channels, GpioPinStm& breakPin, GpioPinStm& breakPin2, const Config& config);
        ~PwmStmBase();

        void SetBaseFrequencyImpl(Hertz baseFrequency);
        void StartImpl(infra::MemoryRange<const DutyCycle> dutyCycles);
        void StopImpl();

    private:
        struct Channel
        {
            Channel(uint8_t timerOneBasedIndex, const ChannelConfig& config);

            uint8_t index;
            bool complementary;
            PeripheralPinStm pin;
            std::optional<PeripheralPinStm> complementaryPin;

            DutyCycle dutyCycle{};
        };

        struct CompareScale
        {
            uint64_t period;
            uint32_t maximum;
            bool countsDown;
        };

        void ConfigureTimeBase();
        void ConfigureTriggerOutput();
        void ConfigureChannel(const Channel& channel, const ChannelConfig& config);
        void ConfigureBreakAndDeadTime();
        void AddBreakInputs(TIM_BreakDeadTimeConfigTypeDef& init) const;
        void ClaimBreakPins(uint8_t timerOneBasedIndex, GpioPinStm& breakPinToUse, GpioPinStm& breakPin2ToUse);
        bool HasBreakSourceSelection() const;
        void ForgetBreakSources();
        void ConfigureBreakSources();
        void ConfigureBreakSources(uint32_t line, const std::optional<BreakInput>& input, bool hasPin);
        void ConfigureBreakSource(uint32_t line, uint32_t source, bool enable, bool activeHigh);
        void DisableOutputs();
        CompareScale Scale() const;
        void SetDutyCycle(Channel& channel, DutyCycle dutyCycle, const CompareScale& scale);
        uint32_t TimerClockFrequency() const;
        uint32_t MaximumCompare() const;

        uint8_t timerIndex;
        Config config;
        bool idleStateRequested{ false };
        bool offStateControl{ false };
        bool started{ false };
        bool outputsEnabled{ false };
        TIM_HandleTypeDef handle{};
        infra::BoundedVector<Channel>::WithMaxSize<maxChannels> channels;
        std::optional<PeripheralPinStm> breakPin;
        std::optional<PeripheralPinStm> breakPin2;
    };

    // The Start() overload used must match the number of channels constructed.
    class PwmStm
        : public PwmStmBase
        , public SingleChannelPwm
        , public TwoChannelsPwm
        , public ThreeChannelsPwm
        , public FourChannelsPwm
    {
    public:
        PwmStm(uint8_t timerOneBasedIndex, infra::MemoryRange<const ChannelConfig> channels, const Config& config = Config());
        PwmStm(uint8_t timerOneBasedIndex, infra::MemoryRange<const ChannelConfig> channels, GpioPinStm& breakPin, const Config& config = Config());
        // Either pin may be dummyPinStm.
        PwmStm(uint8_t timerOneBasedIndex, infra::MemoryRange<const ChannelConfig> channels, GpioPinStm& breakPin, GpioPinStm& breakPin2, const Config& config = Config());

        void SetBaseFrequency(Hertz baseFrequency) override;
        void Start(DutyCycle globalDutyCycle) override;
        void Start(DutyCycle dutyCycle1, DutyCycle dutyCycle2) override;
        void Start(DutyCycle dutyCycle1, DutyCycle dutyCycle2, DutyCycle dutyCycle3) override;
        void Start(DutyCycle dutyCycle1, DutyCycle dutyCycle2, DutyCycle dutyCycle3, DutyCycle dutyCycle4) override;
        void Stop() override;
    };
}

#endif
