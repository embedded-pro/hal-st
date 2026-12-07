---
title: "STM32WB55 wireless coprocessor upgrade"
type: architecture
status: approved
version: 2.7.0
date: 2026-12-07
---

# STM32WB55 Wireless Coprocessor Upgrade

STM32CubeProgrammer upgrades the firmware of CPU2, the wireless stack and the firmware upgrade services (FUS),
through its firmware upgrade services panel. `hal::WirelessCoprocessorUpgradeWb` does the same from the application on CPU1.
A product in the field upgrades FUS and the wireless stack with images that it received over its own transport.

The procedure follows AN5185, ST firmware upgrade services for STM32WB Series [1]. The design is in
[wireless_coprocessor_upgrade.md](../../../doc/design/wireless_coprocessor_upgrade.md); this document tells how to use it on the STM32WB55.

## Components

| Component                                | Role                                                                                                  |
|------------------------------------------|-------------------------------------------------------------------------------------------------------|
| `hal::FirmwareUpgradeServicesWb`         | FUS commands over SHCI, and the device information table: versions, stack type, SFSA, `LastFusActiveState` |
| `hal::CoprocessorImageStagingWb`         | Stages images in a flash that the application supplies, checks them, and copies them below the SFSA  |
| `hal::WirelessCoprocessorUpgradeWb`      | Makes the upgrade plan, runs it across resets from a journal, and confirms each step                  |
| `hal::SystemTransportLayerWb`            | `OnFirmwareUpgradeServicesRunning()` reports that CPU2 came up running FUS instead of the wireless stack |
| `hal::FlashCoordinatedWithWirelessStack` | `FirmwareUpgradeServicesReady()` releases flash operations while FUS runs                             |

The components are in `hal_st.wireless_coprocessor_upgrade`, apart from the BLE stack in `hal_st.ble_middleware`: link both.
The logic builds for the host, with unit tests in `test/`. Only `FirmwareUpgradeServicesWb.cpp` is target code.

## Version matrix

| Running FUS   | Can install                                  | Stack formats it installs                      |
|---------------|----------------------------------------------|------------------------------------------------|
| < 1.2.0       | FUS 1.2.0 only                               | legacy (magic `0x23372991`)                    |
| 1.2.0         | FUS 2.x                                      | legacy                                         |
| 2.x           | newer FUS 2.x                                | legacy, and pairing data migration (`0xB10C8B99`) |

FUS 1.2.0 carries the version `0xFFFFFFFF` in its footer, so that every earlier FUS installs it.
STM32CubeWB v1.24.0 ships FUS 2.2.0 and stacks in the pairing data migration format: from FUS 1.1.x, install FUS 1.2.0 first.

On the bench (NUCLEO-WB55RG), FUS 1.1.1 asked to install FUS 2.2.0 directly stayed in "FUS upgrade ongoing"
(`LastFusActiveState` 0x20). It answered no command until a power cycle, and then refused `FW_DELETE`.
The plan refuses this upgrade (`intermediateMissing`).

## Image placement

FUS takes no image address. It looks for the image directly below the secure flash start address (SFSA, the start of CPU2's flash).
The image goes where AN5185 section 2.1 and STM32CubeProgrammer put it:

- FUS image: `SFSA - size`, rounded down to a page
- Stack, pairing data migration format: `SFSA - size - NVM section`, rounded down to a page; the NVM section size is in the image footer.
  With SFSA below the FUS start (0xF4: FUS v2 kept the NVM section, SFSA 0xF0, or a stack is installed): `SFSA - size`.
  Both give ST's 0x080D0000 for the full stack 1.21 to 1.24 after a delete.
- Stack, legacy format: `SFSA - size` under FUS 2.x, and one page lower under FUS 1.x

The plan deletes an installed stack before it installs another, as STM32CubeProgrammer does with `firstinstall=0`
(AN5185 FAQ). The SFSA then moves up to the start of FUS, and the stack goes to ST's address (0x080D0000 for the full stack 1.21 to 1.24).
BLE stops until the new stack runs, so every image is staged before the plan starts. Pairing data stays: FUS v2 keeps the NVM
section on delete. Bench finding (issue #158): with 1.24.0 installed, FUS 2.2.0 reported `FUS_STATE_IMG_CORRUPTED` for an intact 1.23.0
image placed below it, kept 1.24.0 and stayed in FUS.

## Use

```cpp
// Flash regions of the application and its data, as offsets in the internal flash
static const std::array<hal::WirelessCoprocessorUpgradeWb::Region, 1> applicationRegions{ { { 0, 0x40000 } } };
// Slots in the staging flash: first sector and number of sectors. The staging flash may be internal or external.
static const std::array<hal::CoprocessorImageStagingWb::Slot, 3> slots{ { { 0, 16 }, { 16, 16 }, { 32, 48 } } };

static hal::FlashCoordinatedWithWirelessStack flash{ internalFlash, watchdog };
static hal::FirmwareUpgradeServicesWb firmwareUpgradeServices;
static hal::CoprocessorImageStagingWb staging{ stagingFlash, infra::MakeRange(slots) };
static hal::WirelessCoprocessorUpgradeWb upgrade{ flash, journalSector, staging, firmwareUpgradeServices, infra::MakeRange(applicationRegions),
    [](hal::WirelessCoprocessorUpgradeWb::Outcome outcome)
    {
        // idle, stepDone, planDone, stepFailed or powerCycleRequired
    } };

// Wireless stack ready, from the onInitialized callback of SystemTransportLayerWb
upgrade.Resume(hal::RunningFirmware::wirelessStack);

// FUS ready
systemTransportLayer.OnFirmwareUpgradeServicesRunning([]()
    {
        flash.FirmwareUpgradeServicesReady();
        upgrade.Resume(hal::RunningFirmware::firmwareUpgradeServices);
    });
```

`internalFlash` spans the internal flash from `FLASH_BASE`, with the page size as sector size, as `hal::FlashHomogeneousInternalStm` does.
Construct the upgrade object at start-up, before CPU2 reports ready: it starts the ready timeout.

To upgrade:

1. Check the layout once: `upgrade.CheckLayout()` lists each overlap of the journal, the install area or an internal staging slot
   with an application region or with another upgrade area.
2. Read the versions: `upgrade.Information()` gives the FUS version, the stack version and type, the SFSA and,
   while FUS runs, `LastFusActiveState`.
3. Stage each image: `staging.Begin(slot, size, onReady)`, then `staging.Write(chunk, onDone)` for each chunk in order,
   then `staging.End(integrity, onChecked)`. The data must stay valid until `onDone`. `integrity` is the application's
   `hal::CoprocessorImageIntegrity`, for instance a SHA-256 against the digest received with the image.
   `End` reads the image back, runs the integrity check and parses the footer; only an image that passes is staged.
4. `upgrade.MakePlan()` returns the steps, or a refusal: `nothingToDo`, `intermediateMissing`, `stackNeedsNewerServices`,
   `pendingUpgradeWithoutImage`, `doesNotFit`, `layoutOverlap` or `secureAreaNotReleased`.
5. `upgrade.Start(plan)`. The device resets several times. After each reset, the plan continues from `Resume()`.
   Each step reports `stepDone`; the end reports `planDone`.

## Recovery

- **Result check.** FUS restarts during a command and its status is not reliable: on the bench each FUS upgrade reported
  `FUS_STATE_ERR_UNKNOWN` and still succeeded. The component confirms each step from the device information table only.
  While FUS runs, a stack is installed when the table's stack version is not 0xFFFFFFFF (AN5185). The stack type byte is
  not used: on the bench it did not show 1.24.0 while FUS 2.2.0 ran.
  FUS is not busy between its resets while it installs. A step that the table does not confirm for
  `Config::timing.idlePollsBeforeRetry` polls (3 polls of `Config::timing.statusPollInterval`, 10 s as in ST's BLE_Ota) is retried. Each busy poll and each reset starts that time again.
  A step that the table already shows as done is not repeated after a reset.
- **Torn writes.** A journal record or a staging descriptor torn by a power loss is ignored. A staged image whose checksum
  changed in flash is not staged after a reset.
- **Retries.** A step that the table does not confirm is retried `Config::maxRetries` times. An install sends the command again.
  It copies the image again only when the install area differs from the staged image: FUS installs from that area, and an erase
  during the install leaves no stack. On the bench this happened with a 1 s settle time.
  Then the outcome is `stepFailed` for that step, and the journal is erased.
- **Pending FUS upgrade.** With `LastFusActiveState` in 0x20 to 0x2F, FUS refuses `FW_DELETE`. The plan installs a newer FUS
  first, and refuses the plan without one. The component never sends a delete while the table shows the pending upgrade.
- **Power cycle.** A command busy for longer than `Config::timing.commandTimeout`, or no ready event within `Config::timing.readyTimeout`
  after a reset while a plan runs, gives `powerCycleRequired`. Software cannot recover this state. The journal stays;
  after the power cycle, `Resume()` continues the plan.
- **FUS that never ran.** It reports an error state until the device resets once. As ST's BLE_Ota application does,
  the component resets the device once before the first command.
- **Secure area not released.** An interrupted install can leave no stack and SFSA below the FUS default
  (0xF4, or 0xF0 with FUS v2 pairing data; AN5185 table 5). FUS does not recover this by itself. A retry that finds this state
  gives `secureAreaNotReleased` and erases the journal; `MakePlan()` refuses with `secureAreaNotReleased`. The threshold is
  `Config::firmwareUpgradeServicesStart` minus `Config::maxPairingDataSize`. AN5185 FAQ: erase all flash below SFSA, then
  power off and on. That erases the application: use STM32CubeProgrammer.
- **CRC clock.** FUS checks each image with the CRC unit but does not clock it (AN5185 table 4).
  `SystemTransportLayerWb` enables the CPU2 CRC clock before it starts CPU2, as the system bootloader does.
- **No footer magic in the application.** FUS looks for footer and tag magic numbers anywhere in user flash
  (AN5185 §6.4, table 20). A copy in the application binary can make `FwUpgrade` fail with error 2. The parser keeps only
  masked copies. Run `cmake -DBINARY=<app.bin> -P CheckNoFooterMagic.cmake` after each build; the validation firmware does.
- **No flash writes during a FUS command.** AN5185 §1.5: CPU1 and SWD must not write or erase flash or option bytes, or change
  PWR or RCC, during an install or delete. Disconnect the debugger: FUS resets the device several times.
- **FUS left running.** When FUS runs and a stack is installed, `MakePlan()` returns a plan that starts the stack.

## Limits

- An SHCI command blocks the event loop until CPU2 answers it. A CPU2 that never answers blocks until the watchdog resets the device.
- FUS verifies the image signature itself. ST's images are encrypted and signed, and are installed as delivered.
- The image footer gives no stack type. The plan compares stack versions only, and installs only a newer stack.
  `MakePlan(PlanOptions{ true })` also installs an older stack. FUS refuses an older FUS, and the plan never asks for one.
- After a delete, the install address depends on the new SFSA. The component checks it again before the copy.
- STM32CubeProgrammer FUS commands write their operator to CPU1 sectors 0 and 1, so the application must be flashed again after them.
  This component writes only the journal sector, the install area and the staging slots.

## References

[1] AN5185, ST firmware upgrade services for STM32WB Series, https://www.st.com/resource/en/application_note/an5185-st-firmware-upgrade-services-for-stm32wb-series-stmicroelectronics.pdf
