Bugs worth fixing first

[done] 1. VST3 plugins probably never see the tempo or song position. Vst3PluginInstance.cpp fills in the tempo but sets none of the validity flags (kTempoValid, kProjectTimeMusicValid, kBarPositionValid, kTimeSigValid). The VST3 spec says plugins should ignore fields that aren't flagged as valid, so tempo-synced delays, LFOs and arpeggiators in VST3 synths like Vital likely run at their own default tempo or don't sync to the bar. The fix is small: set the flags, plus song position in beats from ctx.positionBeats and the bar start.
[done] 2. Plugins are always told the song is in 4/4. Both backends hard-code it, even though the project supports time signature changes. ProcessContext would need the current signature and bar start (the engine already has the time-signature map). CLAP has the same gap for bar position.
[done] 3. Losing work silently. Closing the window or using Open replaces the project without asking, even with unsaved changes. A failed load only prints to the terminal, so in the app it looks like nothing happened. A "saved" flag (compare the project's revision to the one at the last save), a save / don't save / cancel prompt, and an error toast for failed loads would cover it.
[done] 4. Clicks at audio clip edges. Audio clips start and stop abruptly, so trimming a clip mid-waveform (or a clip that starts mid-sound) makes an audible click. A fixed ~2–5 ms fade at each edge fixes this. MIDI preview notes already do something similar.

Mixing basics

[done] 5. Pan. There's no pan anywhere yet. AGENTS.md lists fader/pan as pending. It should be a Param like volume, so it's automatable for free.
[done] 6. Faders don't follow automation. During playback the volume fader stays at its static value while automation moves the actual level. It would be clearer to show the automated value and make the fader read-only (or dimmed) while it's automated.

Workflow

[done] 7. Timeline snap: no dropdown. Dragging clips, automation, the loop and the playhead snaps to half of the ruler's beat lines (eighth notes, 0.5 beats). Recording start, paste and new clips keep the fine 1/16 snap.
[done] 8. A few shortcuts: Home/Enter to return to the start, L to toggle the loop, and a key for the metronome. Small, but you use them constantly.
[stage 1 done] 9. Plugin latency compensation by read-ahead: each track renders its timeline ahead by its path latency (own plugins + buses + master inserts), with a silent pre-roll on play/export. Stage 2: support the loop seam (compensation is currently off while looping). Later: low-latency monitoring, latency readout.

Smaller polish

[dropped] 10. Metronome volume control: built, then removed at your request.
[done] 11. Automation: "last touched" parameter learn, and showing the plugin's own value text on lanes ("2.4 kHz"), the follow-ups from the plugin automation work.
[done] 12. Autosave / crash recovery: periodically save to a recovery folder. This pairs naturally with #3.
