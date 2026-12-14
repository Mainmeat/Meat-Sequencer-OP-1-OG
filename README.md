# Meat Sequencer: a drum and synth sequencer for the original OP-1 (Opus 2)

Meat records what you play on the drum or the synth and shows it on a simple grid. Every hit lands on the nearest
16th. Each part (a drum key, or a note on the synth) then gets its own swing, feel, note length, level or pitch,
echoes, mute and loop length, so parts can run against each other (polymeter). Each instrument has four sequences
you can switch between in time.

It is an `.opmod` plugin for Opus 2 on the original OP-1 (firmware 246).

## Install

Copy `meat.opmod` into the `mods` folder on your OP-1 (disk mode) and restart. Then choose **meat** in the drum's or
the synth's sequencer list (shift + the sequencer key), and open its page with the sequencer key. Your sequences are
saved on the OP-1 and come back after a restart.

## Controls (on Meat's page)

| Control | What it does |
|---|---|
| rec | A bar's count-in (4 3 2 1 and a click), then records what you play round the loop. Rec while playing adds on top; rec again stops adding |
| play | Plays the loop |
| stop | Stops. Shift + stop clears the take |
| sequencer key | Turns Meat off and on, like the OP-1's own sequencers |
| blue | Chooses a part: all, or one row |
| green | Swing of the part, 50% to 75% (the same in all four sequences) |
| white | Feel of the part: uptight, on beat, lazy |
| orange | On "all": the loop length (1-64 steps). With a part chosen: that part's own loop length |
| blue press | Mutes the part |
| green press | Latch: a key that starts the loop away from Meat's page (into the tape, say) leaves it playing when you let go of a key |
| orange press | Resets every part's loop back to the whole loop, all in line |
| shift + blue, green, white or orange press | Sequence 1, 2, 3 or 4; it comes in on the next 16th and keeps the beat |
| shift + blue | Note length of the part |
| shift + green | Synth: the part's pitch. Drum: its level |
| shift + white | drrr: 1-4 echoes in time |
| shift + orange | Eraser: erases hits as the cursor rolls over them, a beat a click |

Away from Meat's page, holding a key plays the loop from the top (on the synth, transposed by the key). Let go and it
stops, unless latch is on. Parts shorter than a bar start again on each bar's one, so odd lengths always line up
again. A new part starts in the groove of the busiest one.

## Notes

- The click is mixed into the OP-1's output during the count-in and while recording, so it is also recorded to tape
  if the tape is recording.
- The OP-1 plays one instrument at a time: on the synth's screens the drum loop keeps time silently.
- A shortened drum part can't be cut on its own while another drum part is ringing (the OP-1 mixes the drum keys
  into one sound), so Meat waits a beat after an unshortened hit before cutting.
- The held key does not transpose the drums: Opus doesn't offer that to plugins.
- Memory: about 29 KB of code and 85 KB of working memory (the eight sequences). The saved file is about 85 KB.

## Source

`source/` holds Meat's code (`meat.c`, `meat_font.h`) and its manifest. It builds with the Opus 2 plugin kit:
`python plugin_tool.py build plugins/<folder>`.

## Version

0.3.0, used on an original OP-1 running Opus 2.
