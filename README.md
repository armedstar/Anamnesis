```text
 █████╗  ███╗  ██╗  █████╗  ███╗   ███╗ ███╗  ██╗ ███████╗ ███████╗ ██╗ ███████╗
██╔══██╗ ████╗ ██║ ██╔══██╗ ████╗ ████║ ████╗ ██║ ██╔════╝ ██╔════╝ ██║ ██╔════╝
███████║ ██╔██╗██║ ███████║ ██╔████╔██║ ██╔██╗██║ █████╗   ███████╗ ██║ ███████╗
██╔══██║ ██║╚████║ ██╔══██║ ██║╚██╔╝██║ ██║╚████║ ██╔══╝   ╚════██║ ██║ ╚════██║
██║  ██║ ██║ ╚███║ ██║  ██║ ██║ ╚═╝ ██║ ██║ ╚███║ ███████╗ ███████║ ██║ ███████║
╚═╝  ╚═╝ ╚═╝  ╚══╝ ╚═╝  ╚═╝ ╚═╝     ╚═╝ ╚═╝  ╚══╝ ╚══════╝ ╚══════╝ ╚═╝ ╚══════╝
```

A VCV Rack module developed by The Will of Noise

----------------------------------------------------------------------------------

*-Overview-*

A N A M N E S I S

Catch the moment. Release into sound.

A N A M N E S I S is a sampler that records from the computer's microphone or an audio interface, or plays a WAV file you drop onto the panel.

The screen shows the waveform and the time. Record, play, and loop sit under it. A trigger restarts the sample, and the left and right outputs send it into the rest of the patch.

----------------------------------------------------------------------------------

*-Features-*

– Two sources
 • Input records from a selected computer input
 • File plays an imported WAV
 • The Source menu also chooses the microphone or interface channel, and imports a WAV

– Recording
 • Up to 60 seconds
 • The record button becomes a stop square while a take is running
 • A new recording replaces the previous take

– Playback and loop
 • Play starts from the beginning. Click again to stop
 • While playing, the play icon becomes a white square
 • Loop repeats until it is turned off, then finishes the current pass
 • The trig input restarts playback from the beginning

– Waveform screen
 • Shows the take or the loaded file
 • Time is shown as minutes, seconds, and hundredths

– Control
 • Chooses a MIDI device
 • A note starts playback from the beginning

– Keyboard, while the mouse is over the module or the module is selected
 • Space starts and stops playback
 • R starts and stops recording
 • L turns loop on or off
 • X stops playback, loop, and recording

– Files
 • WAV import from the Source menu, the right-click menu, or by dropping a file on the panel
 • 8, 16, 24, and 32-bit PCM, and 32-bit float
 • Files longer than 60 seconds keep the first 60 seconds

– Outputs
 • Left and right
 • A mono recording or file is sent to both outputs

----------------------------------------------------------------------------------

*-Installation-*

Build from source (Rack SDK Makefile)

1. Clone this repository:

   git clone https://github.com/armedstar/Anamnesis.git
     cd Anamnesis
2. Point Make to your Rack SDK location:

   export RACK_DIR=/path/to/Rack-SDK
3. Build and install:

   make
     make install
4. Restart VCV Rack.

Add **Anamnesis / Sampler** from the module browser.

----------------------------------------------------------------------------------

*-Module-*

9 HP panel · source and control menus · waveform and time · record, play, and loop · trig, left, and right

----------------------------------------------------------------------------------

*-License-*

GPL-3.0-or-later

The panel font is K2D, licensed under the SIL Open Font License 1.1.

----------------------------------------------------------------------------------

*-Author-*

The Will of Noise
