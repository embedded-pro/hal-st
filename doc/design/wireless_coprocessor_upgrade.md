---
title: "Wireless coprocessor upgrade"
type: design
status: approved
version: 0.12.0
date: 2026-12-07
---

# Wireless coprocessor upgrade

## Responsibilities

- Upgrade all coprocessor firmware from the application, without an external programmer: the upgrade services
  firmware (here: *upgrade services*) and the radio stack. The result matches the vendor programmer procedure.
- Report the running versions from the coprocessor information table: upgrade services version, radio stack version and type,
  secure flash start, last upgrade services state.
- Check each received image before it is used: size, footer (type and version), and an integrity check that the application supplies.
- Stage images in a flash that the application supplies, so that the delete and install steps need no transport.
- Make an upgrade plan from the running versions and the staged images. Refuse a plan that the running upgrade services cannot do.
- Run the plan one step at a time. Journal each step so that a reset or a power loss restarts or finishes the step.
- Confirm each step from the information table, not from the command status.
- Detect a pending upgrade services upgrade and an interrupted install, and recover from them.
- Check the flash layout: report when the journal, install area or staging area overlaps the application or its data.

Issue: [#158](https://github.com/embedded-pro/hal-st/issues/158).
Target, vendor procedure, version matrix and use: [usage document](../../hal_st/middlewares/coprocessor/STM32WB55_Wireless_Coprocessor_Upgrade.md).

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

| Operation      | Behaviour                                                                                                |
|----------------|----------------------------------------------------------------------------------------------------------|
| Version report | Returns the information table fields listed in *Responsibilities*. Synchronous: a read of shared memory. |
| Layout check   | Returns each overlap between the upgrade areas and the application regions. Synchronous.                 |
| Stage image    | Begin, write chunks, end. End runs the image check and returns the image type, version and pass/fail.    |
| Make plan      | From the report and the staged images. Returns the ordered steps or a refusal reason. No flash write.    |
| Start plan     | Writes the plan to the journal and runs it. Each step end and the plan end go to the outcome callback.   |
| Resume         | The application calls it once after each reset, when the coprocessor reports which firmware runs.        |

All operations that touch flash or the coprocessor are asynchronous and complete on the event loop.

### Required

| Interface                | Use                                                                                                   |
|--------------------------|-------------------------------------------------------------------------------------------------------|
| Internal flash           | Journal sector and install area. Paged, one write per doubleword between erases.                      |
| Staging flash            | Any flash: internal or external. Holds the staged images and their descriptors across resets.         |
| Coprocessor commands     | Start upgrade services, get state, upgrade, delete stack, start stack, reset the device.              |
| Information table reader | Upgrade services version, stack version and type, secure flash start, last upgrade services state.    |
| Integrity check          | Supplied by the application per image: fed in chunks, returns pass/fail (for example CRC or SHA-256). |
| Application regions      | The flash ranges the application and its data use, for the layout check.                              |
| Timer                    | Polls the coprocessor state.                                                                          |

The application owns the transport. The component never receives images itself.
The transport clocks the integrity unit of the coprocessor before it starts the coprocessor.
The upgrade services use that unit to check an image and do not clock it.

## Behaviour

### Image check

At the end of staging, the component reads the staged image back and checks:

1. The application integrity check passes over the full image.
2. The size is a multiple of four bytes and holds at least one footer.
3. The footers chain from the end of the image: zero, one or two signature footers, then the image footer.
   Each signature footer gives the size of its signature. The image footer gives the type, the version and,
   for the stack format with pairing data migration, the size of the NVM section.
4. The image footer has a known magic: upgrade services, legacy stack or stack with pairing data migration.

The intermediate upgrade services version carries an all-ones version in its footer, so that each earlier version installs it.
The component reads this value as that intermediate version.

Only then does the component write the slot descriptor. A slot without a valid descriptor holds no image.
The coprocessor verifies the vendor signature itself. The component does not decode, change or bypass the signature.

### Plan

Inputs: the version report and the staged images. The rules, in order:

1. Take the newest staged upgrade services image. If it is not newer than the running version, add no upgrade services step.
2. The running upgrade services are older than the intermediate version, and the target is a later major version:
   add an intermediate step first. No intermediate image staged: refuse (intermediate missing).
3. Pending upgrade services upgrade and no newer upgrade services image: refuse (pending upgrade without image).
   With an image, rules 1 and 2 repeat the upgrade before any delete.
4. Take the newest staged stack image. Not newer than the running stack: add no stack steps.
   With the downgrade option, any other version than the running stack is installed. Upgrade services are never downgraded.
5. Stack image with pairing data migration, and final upgrade services that cannot install that format: refuse (stack needs newer services).
6. A stack is installed: add a delete step before the install. The vendor programmer does the same.
7. After an install, add a start step. With no install, add a start step when other steps exist or the upgrade services run.
8. An install area below the lowest allowed address: refuse (does not fit). For a stack, the area is computed with the
   secure flash start after the delete, so a plan never deletes a stack that it cannot replace. An area that overlaps: refuse (layout overlap).
9. No step: refuse (nothing to do).

The version numbers of the intermediate version and of the pairing data migration format are in the usage document.

Step order: upgrade services steps, oldest version first; then delete stack; then install stack; then start stack.

Example: old upgrade services and an old stack, with the intermediate and the newest upgrade services and a new stack staged, give
`install intermediate → install newest → delete stack → install stack → start stack`.

The install address follows the vendor procedure: the end of the image is directly below the secure flash start.
Below the image, the stack reserves its NVM section (pairing data migration format) or, under older upgrade services, one sector.
The NVM section is not reserved again when the secure flash start is already below the upgrade services start: the upgrade
services keep that section after a delete. An image below the address that the upgrade services compute is moved by them.

### Step

Before each step the component reads the information table. A step that the table already shows as done is not repeated.

```mermaid
stateDiagram-v2
    [*] --> checking : install step
    checking --> copied : install area already holds the image
    checking --> copying : install area differs
    [*] --> requested : delete or start step
    copying --> copied : image copied and read back equal
    copied --> requested : radio stack runs
    copied --> issued : upgrade services run
    requested --> issued : upgrade services run after the reset
    requested --> reset : upgrade services report an error and never ran before
    reset --> issued : after the device reset
    issued --> done : not busy and the information table shows the expected result
    issued --> retry : not busy and not confirmed for the settle time
    issued --> issued : reset
    retry --> checking : retries left, install step
    retry --> requested : retries left, other step
    retry --> failed : no retries left
    done --> [*]
    failed --> [*]
```

- *checking*: compare the install area with the staged image. Read only.
- *copying*: erase the install area and copy the staged image to it. The staged image is checked against its descriptor
  checksum before and after the copy.
- *requested*: the radio stack runs. The component asks the coprocessor to start the upgrade services. The device resets.
- *issued*: the command status is not used. The upgrade services restart during a command and report false errors.
  Where the upgrade services never ran before, they report an error until one device reset. The component resets once first.
- Polling: idle and error both count as not busy. The upgrade services restart during an install, and are not busy between restarts
  while the install is not complete. After each poll that is not busy, the component reads the information table. The step is done
  when the table confirms it. The step is retried only when the table has not confirmed it for the settle time (configurable,
  default 30 s). Each busy poll and each reset starts the settle time again. The poll interval is the vendor's (configurable,
  default 10 s): each poll is a command that the upgrade services handle during the install.
- The component writes no flash between the command and the result. A retry erases the install area only when the area differs
  from the staged image. Erasing the area while the upgrade services install from it destroys the old and the new stack
  (bench finding, issue #158).
- *confirming*: the expected result per step:

| Step                     | Confirmed when the information table shows                           |
|--------------------------|----------------------------------------------------------------------|
| Install upgrade services | the target version or newer, and no pending upgrade services upgrade |
| Delete stack             | no stack                                                             |
| Install stack            | the target stack version                                             |
| Start stack              | the radio stack runs with the target version                         |

### Journal and recovery

The journal is one internal flash sector with append-only records of one doubleword. The plan records come first,
then one commit record. A plan without its commit record is not active. Then each transition of the current step
appends one record. On *Resume*, the component reads the last record of the current step:

| Last record          | Action                                                                    |
|----------------------|---------------------------------------------------------------------------|
| no active plan       | Report idle.                                                              |
| none, copying, retry | Start the step again.                                                     |
| copied, reset        | Request the upgrade services or send the command.                         |
| requested            | Upgrade services run: send the command. Radio stack runs: retry the step. |
| issued               | Upgrade services run: poll, then confirm. Radio stack runs: confirm.      |
| all steps done       | Erase the journal and report the plan done.                               |

Retries per step are limited (configurable, default 2). A failed step erases the journal; the outcome names the step.
Each record holds a checksum of its fields. A record torn by a power loss fails the checksum and is skipped:
its action never started, and the step continues from the record before it.
A complete record that does not fit the plan erases the journal.

The component reports "power cycle required" and keeps the journal when:

- a command stays busy longer than the command timeout, or
- the coprocessor reports no ready event within the ready timeout after a reset, while a plan is active.

Only a power cycle clears this state; software cannot do it. After the power cycle, *Resume* continues the plan.

The component reports "secure area not released", erases the journal and stops when a retry finds no stack and a secure flash
start below the lowest start without a stack (the upgrade services start minus the largest pairing data area, configurable).
The upgrade services do not recover this state by themselves; a retry cannot help. *Make plan* refuses a plan in this state.
The vendor recovery erases all flash below the secure flash start, then power cycles the device. That erases the application,
so only an external programmer can do it.

A pending upgrade services upgrade blocks the delete command. Rule 3 of the plan finishes that upgrade before any delete.
The component also checks the table before the delete and fails the step instead of sending a delete that the upgrade services refuse.

### Staging

The application supplies the staging flash and its slots. Slots must not overlap. Each slot holds a descriptor (size and checksum) and one image.
The application writes the image in chunks of any size; the component writes doublewords. A plan uses only images that passed the check.
The staged images stay until the application discards or stages over them. A discard erases the whole slot: the upgrade services find
any footer left in flash and try to install it. After a delete, the radio is not available
until the new stack runs: every image that the plan needs is in the staging flash before the plan starts.

### Flash layout check

The component computes these areas: the journal sector, the install area (from the secure flash start and the staged images;
a stack image goes where it is installed after the delete),
and the staging slots when the staging flash is the internal flash. The component knows that only when the staging
uses the same flash interface as the upgrade: internal staging through another interface is not checked. It reports each overlap with an application region,
and each staging slot that overlaps the journal or the install area. *Make plan* refuses a plan when an area overlaps.
Before each copy, the component checks the install address again, because a delete moves the secure flash start.

## Constraints & Limitations

- A coprocessor command blocks the event loop until the coprocessor answers it. A coprocessor that never answers blocks until
  the watchdog resets the device; the ready timeout then reports "power cycle required". Long operations are polled with a timer.
- The upgrade services look for footer magic values anywhere in application flash. The application image must not hold
  them: the component keeps only masked copies, and a build check scans the image.
- The footer layout and magic values come from the vendor image format. A new format needs a change of the component.
- The image footer gives no stack type. The plan compares the stack version only.
- A slot descriptor written partly by a power loss has no valid marker: the slot holds no image. Each scan checks the image checksum.
- The install area is below the secure flash start. The install area after a delete is known only after the delete; the copy checks it.
- The radio is not available from the delete until the new stack runs.
- During an upgrade services command, the application and the debug port must not write flash or option bytes, or change the
  power or clock configuration. The device resets several times during the command; a debugger connected through it can lose the target.
- A power loss during the upgrade services self-update can leave the coprocessor unresponsive until a power cycle (bench finding, issue #158).
- The vendor programmer writes to the first application sectors during its own upgrade commands. This component writes only
  the journal, the install area and the staging slots.
