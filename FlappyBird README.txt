================================================================================
                        FLAPPY BIRD - BARE-METAL UEFI
================================================================================

A freestanding, bare-metal x86-64 UEFI implementation of Flappy Bird written in 
pure C17. It runs directly on UEFI firmware with zero external dependencies—no 
libc, no gnu-efi, and no EDK2 required.

--------------------------------------------------------------------------------
FEATURES
--------------------------------------------------------------------------------
* Zero Dependencies: Self-contained minimal UEFI ABI definitions with compile-time
  `_Static_assert` layout verification.
* Custom Graphics Engine: Software-rendered 320x240 logical canvas with integer
  scaling, parallax scrolling, custom 5x7 bitmap font, and GOP Blt() output.
* 10 Progressive Levels: Increasing scroll speeds, narrower pipe gaps, vertical
  pipe oscillation, and distinct visual themes (Sunny Day, Golden Hour, 
  Starry Night, Aurora, Storm with rain/lightning, Inferno with embers, etc.).
* Built-in Autopilot: Includes an AI Demo mode that calculates pipe arrival 
  trajectories and plays automatically.
* Persistent High Scores: Saves your best score directly to motherboard NVRAM 
  via UEFI Runtime Services (`FlappyBirdBest` variable).
* Hardware-Timed Loop: Runs at a locked 60 Hz using periodic UEFI timer events.

--------------------------------------------------------------------------------
BUILDING FROM SOURCE
--------------------------------------------------------------------------------
Because the code uses freestanding C17 and the Microsoft x64 ABI (`ms_abi`), 
you can compile it directly into a PE32+ EFI executable using Clang or MinGW-w64 
without needing any external SDK headers.

Using Clang (Linux / macOS / Windows):
  clang -target x86_64-unknown-windows -ffreestanding -fno-stack-protector \
        -fshort-wchar -mno-red-zone -O2 -nostdlib -Wl,-entry:efi_main \
        -Wl,-subsystem:efi_application -fuse-ld=lld \
        FlappyBird.c -o FlappyBird.efi

Using MinGW-w64 GCC:
  x86_64-w64-mingw32-gcc -ffreestanding -fno-stack-protector -fshort-wchar \
        -mno-red-zone -O2 -nostdlib -Wl,--subsystem,10 -e efi_main \
        FlappyBird.c -o FlappyBird.efi

Optional Build Flags:
  -DTURBO_STEPS=N     Simulate N physics ticks per frame (useful for testing).
  -DDEMO_BIAS=N       Adjust autopilot vertical aim offset (default: 12).
  -DDEMO_LOOKAHEAD=N  Adjust autopilot trajectory lookahead ticks (default: 28).

--------------------------------------------------------------------------------
HOW TO RUN / BOOT
--------------------------------------------------------------------------------
1. QEMU (Testing in a Virtual Machine):
   Place `FlappyBird.efi` inside a directory (e.g., `esp/EFI/BOOT/BOOTX64.EFI`)
   and launch QEMU with OVMF firmware:
     qemu-system-x86_64 -bios /usr/share/ovmf/OVMF.fd -drive format=raw,file=fat:rw:esp

2. UEFI Shell:
   Copy `FlappyBird.efi` to any FAT32 partition, boot into a UEFI shell, and run:
     fs0:\> FlappyBird.efi

3. Bare-Metal Hardware (USB Drive):
   Format a USB flash drive as FAT32, create the folder structure below, and 
   boot your PC from the USB drive (disable Secure Boot in BIOS/UEFI first):
     <USB_ROOT>/EFI/BOOT/BOOTX64.EFI

--------------------------------------------------------------------------------
CONTROLS
--------------------------------------------------------------------------------
Title Screen:
  Left / Right / Up / Down : Select starting level (1 - 10)
  Space / Enter / W        : Start game
  A                        : Start AI Demo mode
  ESC                      : Exit back to UEFI firmware / shell

In-Game:
  Space / Enter / W / Up   : Flap
  P                        : Pause / Unpause
  ESC                      : Return to Title Screen

--------------------------------------------------------------------------------
SYSTEM REQUIREMENTS
--------------------------------------------------------------------------------
* Architecture: x86-64 (AMD64 / Intel 64)
* Firmware:     UEFI 2.x with Graphics Output Protocol (GOP) support
* Display:      Minimum 640x480 resolution (automatically scales to fit)
================================================================================
