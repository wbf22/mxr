# mxr

MXR is a open source DAW without paid features. We tried our best to make it simple and frictionless to use. 

Features:
- record audio
- record midi with midi instruments
- midi note editor
- quantize midi notes
- VST3 and Clap plugin support for both instruments and effects
- duplicate, edit, copy, audio and midi clips
- plugin chains per track
- metronome and count in
- track routing (route track outputs to buses)
- multi channel audio routing
- color tracks

Known Limitations
- only VST3 and Clap plugins are supported currently
- only runs on Linux and Mac so far

![](screenshot.png)

If you really like mxr and would like to support us here's our github sponsers link https://github.com/sponsors/wbf22


## Installing

We've included an .deb installer for linux distros that are debian based. You can download that here:
https://github.com/wbf22/mxr/releases/latest


## Getting Started

When you first open a mxr you'll probably want to get setup with your audio and midi inputs. MXR automatically detects those on your system and puts them in drop down on the top. All you need to do is select the device you want to use. 

Then you will probably want to install some VST or CLAP plugins on your device. Some of our favorites can be downloaded here:

Synths and Instruments
- https://vital.audio/#getvital
- https://surge-synthesizer.github.io/downloads/
- https://decomposer.de/sitala/#downloads

Effects
- https://github.com/michaelwillis/dragonfly-reverb/releases/tag/3.2.10
- https://lsp-plug.in/?page=download

After doing so you can click on the source or 'add plugin' button on a track, and hit the 'scan plugins' button in the dialog to rescan.

## Tips

Here are some of the most useful tips that you'll want to know
- **setup midi and audio devices**: the drop downs at the top allow you to select your preferred device. These are automatically deiscovered by MXR on startup. If you don't see a device just restart MXR
- **duplicating clips**: select one or click and drag to select multiple, then hit `shift+d`
- **edit midi**: double click a midi clip
- **trim clips**: grab either end of a clip and click and drag to trim it
- **record**: hit the `rec` button on a track, or `r` with a track selected
- **open a plugin**: hit the open button on a plugin or insturment in the track header
- **looping**: you can loop a section of a song by ctrl + click and dragging on the measure bar at the top of the timeline. Double click the loop to remove it. 'l' also disables or enables the loop.
- **mute/solo**: mute or solo a track by hitting the `m` or `s` buttons on the track header
- **pan**: drag the small slider next to a track's volume fader; double click it to centre
- **shortcuts**: `space` play/pause, `home` or `enter` back to the start, `l` toggle the loop, `k` toggle the metronome
- **automate a plugin knob**: move the knob in the plugin's window, then open `+ Automation` on its track. It's listed at the top under "Last touched"
- **change time signature**: drag the line on the timeline to where you want to make the time signature change (or to the beginning if you just want to change the starting time signature) and change the dropdown by `time` at the top. To get rid of it later, go to the same spot and change it to the same time signature as the measures before it
- **change tempo**: drag the line on the timeline to where you want to make the tempo change (or to the beginning if you just want to change the starting tempo) and change the dropdown by `tempo` at the top. To get rid of it later, go to the same spot and change it to the same tempo as the measures before it
- **count in**: you can have a count in before recording by enabling the metronome. It will count in a measure before your current position on the timeline before starting. To record without a count in you have to disable the metronome. 
- **track routing**: by default all tracks route into master at the top, but you can modify track routing by hitting the `mix` button at the top
- **audio routing**: you can record from multiple channels in an audio device by hitting the `route` button and selecting an input channel for different tracks. When you hit record on any track after that, input from assigned channels will record on the respective tracks. 

## Building

Build from source with the helper script (it installs system dependencies on the first run):

```sh
./dev.sh setup
./dev.sh run
```


## License

MXR is licensed under the GNU General Public License v3.0 (see [LICENSE](LICENSE)).
This is required because the app links the Steinberg VST3 SDK, which is
GPLv3-or-proprietary dual licensed and used here under GPLv3.

## Credits

We used a few tools and open source libraries to create mxr, so we wanted to say thanks and mention them:
- miniaudio by David Reid https://github.com/mackron/miniaudio (we used this for the audio engine mxr is built on)
- opencode https://opencode.ai/ (an open source ai coding tool like claude code)
- DeepSeek Ai (We built this app using DeepSeek V4.1 Flash)

