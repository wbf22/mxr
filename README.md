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
- **duplicating clips**: select one and hit shift+d
- **edit midi**: double click a midi clip
- **trim clips**: grab either end of a clip and click and drag to trim it
- **record**: hit the 'rec' button on a track
- **track routing**: by default all tracks route into master at the top, but you can modify track routing by hitting the 'mix' button at the top

## Building

Build from source with the helper script (it installs system dependencies on the first run):

```sh
./dev.sh setup
./dev.sh run
```


## Credits

We used a few tools and open source libraries to create mxr, so we wanted to say thanks and mention them:
- miniaudio by David Reid https://github.com/mackron/miniaudio (we used this for the audio engine mxr is built on)
- opencode https://opencode.ai/ (an open source ai coding tool like claude code)
- DeepSeek Ai (We built this app using DeepSeek V4.1 Flash)

