# The ISMA Guitar Pedal

A digital multi-effects guitar pedal and looper built on the **Infineon XMC4700 Relax Kit** for the **EECS 373 Embedded Systems** class.

## Demo
https://github.com/user-attachments/assets/ea581bfe-e7f7-4f73-8deb-66eccf72d6ac


## Features

- **Multi-effects chain**: run up to 4 effects at once from a library of 18 (Noise Gate, Compressor, Boost, Overdrive, Distortion, Fuzz, EQ, Wah, Whammy, Chorus, Flanger, Phaser, Tremolo, Delay, Reverb, Chiptune, Bowed Violin, and Arpeggiator).
- **Presets & tone shaping**: saveable presets (plus built-in clean passthrough, Chiptune, and Bowed Violin presets), a global EQ, noise filter, and output level control.
- **microSD looper**: records persistent WAV loops to a microSD card with overdubbing and loop volume control.
- **Built-in tuner**: live pitch detection on the dry guitar signal with adjustable tuning reference.
- **I2S audio path**: uses an external PCM1808 ADC and PCM5102 DAC over I2S (with fallback support for the XMC4700's on-chip ADC/DAC).
- **Display & controls**: SPI TFT display (HX8357-D), rotary encoders with pushbuttons, footswitches for toggling pedals or running the looper, and an expression pedal jack.

## Development Note

Hardware and peripheral integration was done manually. LLMs were used to bring up the DSP chain faster and implement the UI, since it was not the main focus of the project.

## Docs

- [System Overview](docs/system-overview.md): hardware wiring, peripherals, and firmware architecture
- [Dataflow](docs/dataflow.md): audio signal path and control flow from guitar to amp
- [Looper](docs/looper.md): microSD looper architecture and controls

## Internals
https://github.com/user-attachments/assets/b6b437f5-a433-4f0a-9656-693ce5862d99
