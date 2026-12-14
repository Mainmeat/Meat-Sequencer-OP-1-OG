# Meat Sequencer: a drum and synth sequencer for the original OP-1 (Opus 2)

> **Unofficial community project.** Meat Sequencer is made by Mainmeat for fun. It is not affiliated with, endorsed by or supported by Teenage Engineering. Use it at your own risk.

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

To erase a single note: choose its row with blue, hold shift and turn orange to put the box on it, then tap split.

| Control | What it does |
|---|---|
| rec | A bar's count-in (4 3 2 1 and a click), then records what you play round the loop. Rec while playing adds on top; rec again stops adding |
| play | Plays the loop |
| stop | Stops. Shift + stop clears the take |
| sequencer key | Turns Meat off and on, like the OP-1's own sequencers |
| blue | Chooses a part: all, or one row |
| green | Swing of the part, 50% to 75% (the same in all four sequences). The word "swing" leans further right the more it swings |
| white | Feel of the part: uptight, on beat, lazy |
| orange | On "all": the loop length (1-64 steps). With a part chosen: that part's own loop length |
| blue press | Mutes the part |
| green press | Latch: a key that starts the loop away from Meat's page (into the tape, say) leaves it playing when you let go |
| orange press | Resets every part's loop back to the whole loop, all in line |
| shift + blue, green, white or orange press | Sequence 1, 2, 3 or 4; it comes in on the next 16th and keeps the beat |
| shift + blue | Note length of the part |
| shift + green | Synth: the part's pitch. Drum: its level |
| shift + white | drrr: 1-4 echoes in time |
| shift + orange | Eraser. On "all": sweeps along a beat a click, erasing every hit it rolls over. With a part chosen: moves a box along that part's row a 16th a click, erasing nothing |
| split | Erases the one note in the eraser's box (shift held or not) |

Away from Meat's page, holding a key plays the loop from the top (on the synth, transposed by the key). Let go and it
stops, unless latch is on. Parts shorter than a bar start again on each bar's one, so odd lengths always line up
again. A new part starts in the groove of the busiest one.

## Notes

- The click is mixed into the OP-1's output during the count-in and while recording, so it is also recorded to tape
  if the tape is recording.
- The OP-1 plays one instrument at a time: on the synth's screens the drum loop keeps time silently.
- Shortening a drum part works by briefly silencing the whole drum (the OP-1 mixes the drum keys into one sound, and
  most drum samples play to the end once started). Meat waits a 16th after a normal-length hit before cutting, so
  hits are never chopped at the start, but a long tail (a boomy 808, say) can be cut where a shortened part stops.
- The held key does not transpose the drums: Opus doesn't offer that to plugins.
- Memory: about 30 KB of code and 85 KB of working memory (the eight sequences). The saved file is about 85 KB.

## Source

`source/` holds Meat's code (`meat.c`, `meat_font.h`) and its manifest. It builds with the Opus 2 plugin kit:
`python plugin_tool.py build plugins/<folder>`.

## Disclaimer

Meat Sequencer is an unofficial community project. It is not affiliated with, endorsed by, sponsored by or supported by Teenage Engineering. OP-1 is a trademark of Teenage Engineering AB, used here only to say which instrument Meat runs on.

Meat runs as firmware code on your OP-1. Use it at your own risk. It is provided "as is", without warranty of any kind, express or implied, including fitness for a particular purpose. The author is not liable for any loss of data, damage to your OP-1, or any other harm arising from its use. Back up your OP-1 before installing any mod.

## Licence and credits

Meat Sequencer is © 2026 Mainmeat, released under the GNU General Public License v3.0 (see [LICENSE](LICENSE)).

It is built with the [Opus 2 plugin kit](https://github.com/LizardMan245/opus) by LizardMan, which is licensed under GPL-3.0 with two additional terms (section 7), and they apply to Meat too:

- A modified version must be marked as different from the original.
- A modified version can't use the name "Meat Sequencer".

Third-party parts:

- **Opus 2 plugin kit headers** (LizardMan, GPL-3.0): used to build Meat; not included in this repository.
- **Digit shapes in `meat_font.h`**: the outlines of the OP-1's own digits, %, + and −, taken from the stock font as provided in the Opus 2 plugin kit, and redrawn as strokes.

Meat needs Opus 2, which you get separately from [the Opus site](https://opus-op1.pages.dev/). No Opus or Teenage Engineering firmware is included here.

## Version

1.0.1, used on an original OP-1 running Opus 2. 1.0.1 also loads on hundekraft (it no longer needs a call
hundekraft doesn't have); there, add it through the workshop's "Your plugins" over USB, as copying it in disk mode
doesn't work on hundekraft yet.
