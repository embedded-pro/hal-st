---
title: "Wireless coprocessor upgrade"
type: design
status: draft
version: 0.1.0
date: 2026-12-06
---

# Wireless coprocessor upgrade

Upgrades all coprocessor firmware from the application, without an external programmer:
the upgrade services firmware (here: *upgrade services*) and the radio stack.
The result matches the vendor programmer procedure (AN5185 [1]).
Issue: [#158](https://github.com/embedded-pro/hal-st/issues/158).
Usage, version matrix and class names: [usage document](../../hal_st/middlewares/ble_middleware/STM32WB55_Wireless_Coprocessor_Upgrade.md).

## Responsibilities

- Report the running versions from the coprocessor information table: upgrade services version, radio stack version and type,
  secure flash start, last upgrade services state.
- Check each received image before it is used: size, footer (type and version), and an integrity check that the application supplies.
- Stage images in a flash that the application supplies, so that the delete and install steps need no transport.
- Make an upgrade plan from the running versions and the staged images. Refuse a plan that the running upgrade services cannot do.
- Run the plan one step at a time. Journal each step so that a reset or a power loss restarts or finishes the step.
- Confirm each step from the information table, not from the command status.
- Detect a pending upgrade services upgrade and an interrupted install, and recover from them.
- Check the flash layout: report when the journal, install area or staging area overlaps the application or its data.

## Context

```mermaid
flowchart LR
    App[Application] -- images, chunks --> Upg[Upgrade]
    App -- integrity check --> Upg
    Upg -- versions, plan, outcome --> App
    Upg -- commands, status --> Cop[Coprocessor upgrade services]
    Upg -- read --> Info[Coprocessor information table]
    Upg -- journal, install area --> IFlash[Internal flash]
    Upg -- staged images --> SFlash[Staging flash]
```

## Interfaces

### Provided

| Operation            | Behaviour                                                                                                     |
|----------------------|---------------------------------------------------------------------------------------------------------------|
| Version report       | Returns the information table fields listed in *Responsibilities*. Synchronous: a read of shared memory.      |
| Layout check         | Returns each overlap between the upgrade areas and the application regions. Synchronous.                      |
| Stage image          | Begin, write chunks, end. End runs the image check and returns the image type, version and pass/fail.        |
| Make plan            | From the report and the staged images. Returns the ordered steps or a refusal reason. No flash write.         |
| Start plan           | Writes the plan to the journal and runs it. Each step end and the plan end go to the outcome callback.        |
| Resume               | The application calls it once after each reset, when the coprocessor reports which firmware runs.            |

All operations that touch flash or the coprocessor are asynchronous and complete on the event loop.

### Required

| Interface                | Use                                                                                                    |
|--------------------------|--------------------------------------------------------------------------------------------------------|
| Internal flash           | Journal sector and install area. Paged, one write per doubleword between erases.                      |
| Staging flash            | Any flash: internal or external. Holds the staged images and their descriptors across resets.         |
| Coprocessor commands     | Start upgrade services, get state, upgrade, delete stack, start stack, reset the device.              |
| Information table reader | Upgrade services version, stack version and type, secure flash start, last upgrade services state.   |
| Integrity check          | Supplied by the application per image: fed in chunks, returns pass/fail (for example CRC or SHA-256). |
| Application regions      | The flash ranges the application and its data use, for the layout check.                               |
| Timer                    | Polls the coprocessor state.                                                                           |

The application owns the transport. The component never receives images itself.

## Behaviour

### Image check

At the end of staging, the component reads the staged image back and checks:

1. The size is above the footer size and below the staging slot size.
2. The footer has a known magic. It gives the type (upgrade services or radio stack) and the version.
3. The application integrity check passes over the full image.

The coprocessor verifies the vendor signature itself. The component does not decode, change or bypass the signature.

### Plan

Inputs: the version report and the descriptors of the staged images that passed the check. The rules, in order:

1. Upgrade services image not newer than the running version: skip it.
2. Running upgrade services below 1.2.0 and a 2.x target: a 1.2.0 image must be staged. If not, refuse (`intermediateMissing`).
3. Radio stack image that needs upgrade services 2.x, and the final upgrade services version is below 2.0: refuse (`stackNeedsNewerServices`).
4. Radio stack image with the running stack version and type: skip it.
5. The stack image does not fit between the journal and the running stack: add a delete step before the install.
6. Pending upgrade services upgrade (last state 0x20) and the information table shows the old version: the first step repeats that upgrade.

Step order: upgrade services steps, oldest version first; then delete stack; then install stack; then start stack.

Example: running 1.1.1 with stack 1.17.0, staged 1.2.0, 2.2.0 and stack 1.24.0 gives
`install 1.2.0 → install 2.2.0 → delete stack → install stack 1.24.0 → start stack`.

### Step

Each step follows the same states. The journal gets one record per transition.

```mermaid
stateDiagram-v2
    [*] --> copying : install step
    [*] --> issued : delete or start step
    copying --> copied : image copied and read back equal
    copied --> issued : command sent
    issued --> polling : command accepted or status unreliable
    polling --> confirming : idle after busy, or idle polls reached
    confirming --> done : information table shows the expected result
    confirming --> retry : table shows the old state
    retry --> copying : retries left
    retry --> failed : no retries left
    done --> [*]
    failed --> [*]
```

- *copying*: erase the install area below the secure flash start and copy the staged image to it.
  The address rules follow the vendor programmer (see the usage document).
- *issued*: the command status is recorded but not trusted. The upgrade services restart during an upgrade and report a false error.
- *confirming*: the expected result per step:

| Step                    | Confirmed when the information table shows               |
|-------------------------|----------------------------------------------------------|
| Install upgrade services | the target upgrade services version                     |
| Delete stack            | no stack, and the secure flash start moved up            |
| Install stack           | the target stack version and type                        |
| Start stack             | the coprocessor runs the stack with the target version  |

### Journal and recovery

The journal is one internal flash sector with append-only records. A record holds the step index, the state and a value.
The plan header record holds the staged image descriptors that the plan uses. On *Resume*, the component reads the last record:

| Last record          | Action                                                                                               |
|----------------------|------------------------------------------------------------------------------------------------------|
| none                 | Report idle.                                                                                         |
| copying              | Copy again from the staging flash. The staged image is checked again first.                         |
| copied, issued, polling | Go to *confirming*. If the table shows the old state, retry the step.                            |
| done                 | Start the next step.                                                                                 |
| plan end             | Erase the journal and report the plan outcome.                                                       |

Retries per step are limited (configurable, default 2). A failed step ends the plan; the outcome names the step and the table state.

When the coprocessor answers no command within the command timeout, the component reports `powerCycleRequired` and keeps the journal.
Only a power cycle clears this state; software cannot do it. After the power cycle, *Resume* continues the plan.

A pending upgrade services upgrade blocks the delete command. Rule 6 of the plan finishes that upgrade before any delete,
so the component never sends a delete that the upgrade services refuse for this reason.

### Staging

Each staged image has a slot in the staging flash: a descriptor sector and the image. The descriptor holds the type, version,
size and integrity result. A plan uses only images that passed the check. The staged images stay until the application erases them
or a plan ends with success. After a delete, the radio is not available until the new stack runs: every image that the plan needs
is in the staging flash before the plan starts.

### Flash layout check

The component computes these areas: the journal sector, the largest install area (from the secure flash start and the staged image sizes),
and the staging slots when the staging flash is internal. It reports each overlap with an application region.
*Start plan* refuses a plan when an area overlaps.

## Constraints & Limitations

- A coprocessor command blocks the event loop until the coprocessor answers it (milliseconds). Long operations are polled with a timer.
- The footer layout and magic values come from the vendor image format. A new format needs a change of the component.
- The install area is below the secure flash start. With a stack installed, a large stack image fits only after a delete.
- A power loss during the upgrade services self-update can leave the coprocessor unresponsive until a power cycle (bench finding, issue #158).
- The vendor programmer writes to the first application sectors during its own upgrade commands. This component writes only
  the journal, the install area and the staging slots.

## References

[1] AN5185, ST firmware upgrade services for STM32WB Series.
[2] STM32CubeWB v1.24.0 release notes, "Firmware Upgrade Services Binary Table".
