## 2026-10-15
ps2-web-recomp runtime and translator, unmodified (see core/UPSTREAM_REV)


## 2026-10-15
PS2 test program and PC-side checker


## 2026-10-15
Vita build of the core: VFP and NEON paths, vector-unit translator for ARM


## 2026-10-16
Main-CPU translator: 32-bit compares where values are 32-bit, batched cycle counts; stubs for the slow memory path


## 2026-10-16
Vita app: PS2 speed test on GXM, event-flag waits, 500 MHz request with a measured clock, memory and GPU timings


## 2026-10-17
Version 2: vector programs on the GPU, packets looked up instead of copied, whole DMA chains followed by the vector-unit thread; memory and CPU/GPU sharing measurements


## 2026-10-18
Runner for a real disc image: 64-bit disc reads, GT4's packed program, pads, sound, memory card; exact software renderer


## 2026-10-18
Runner: loader traced and checked against a stand-in disc image past 4 GB


## 2026-10-19
Fix minimum and maximum with the PS2's largest numbers (GT4's race was black on the Vita); saved moments shared between PC and Vita; runner: jump into a saved moment, disc in pieces, timings


## 2026-10-20
GPU renderer for the GS: targets, textures and palettes kept on the GPU, images looked up by fingerprint; replay tool with an OpenGL ES backend


## 2026-10-20
Alpha bit masks, line masks; all recorded scenes match


## 2026-10-21
Vita backend of the GPU renderer, images passed by reference, runner uses it


## 2026-10-21
Stand-in programs place textures on the processor


## 2026-10-21
Runner: start moment inside the app, own shader patcher, pictures and measurements


## 2026-10-22
Lists handed over in pieces, game runs at its own pace, pictures left out when drawing is behind


## 2026-10-22
Textures freed and merged properly, whole blocks copied at once, picture shown kept by value, depth as tall as the picture


## 2026-10-22
Data made for one frame is copied along with its list; PC program with the console's threads for checking


## 2026-10-22
Images that are new go along whole; the DMA channel shows how far a list is


## 2026-10-23
Pictures are shown when the game turns to them, only 3D scenes are left out, waits counted by reason


## 2026-10-23
Test 4: night races without waiting, pictures left out per frame, all vector programs translated, profiler, waits by reason


## 2026-10-23
Profiler never leaves a thread standing


## 2026-10-24
New translator for the main processor's program: functions become functions, registers become variables


## 2026-10-25
Fast translation runs like the old one from every saved moment; checks for it


## 2026-10-25
Upper words of registers only where something looks at them; pointers of the game's own code always lead somewhere


## 2026-10-25
Fewer registers written back: arguments told apart by their use, limits on what unknown code can need


## 2026-10-25
Sound mixed in stretches; the main processor's small vector programs translated ahead of time


## 2026-10-26
Test 5: the new translation of the main processor's program on the Vita, the drawing function asked before it works, time of each thread by kind of work in the log


## 2026-10-26
Sound: settled envelopes and silent voices cost nothing, four samples at once


## 2026-10-27
Strips go straight from the vector unit into the GPU's memory; pictures end properly in menus; device pointers of the start code; finer timers


## 2026-10-27
GS memory is filled block by block and only where something reads it; images for pictures are drawn in, the GPU need not stop


## 2026-10-27
The transform loop of the vector programs written out by hand, straight into the GPU's memory; where the steps of a vector program go


## 2026-10-28
Films: the player's loop over macroblocks and the colour conversion in native code; 128-bit integer instructions as vector instructions


## 2026-10-28
Film pictures stay as the decoder made them until the drawing thread needs their colours


## 2026-10-28
Test 7


## 2026-10-28
Only the first and last packet of the tone pass go to the drawing thread


## 2026-10-29
The most used vertex programs whole in native code: matrix, sides, division, strips; a batch beyond one side of the picture ends early


## 2026-10-29
Test 8


## 2026-10-29
Comparing the vector unit's output: packets of other kinds too


## 2026-10-30
Films on a thread of their own: the emulation thread only reads the stream, pictures become colours right in the GPU's memory, one small packet names them; the colour pass of the races is cut short at last


## 2026-10-30
Differences and masked data of the VIF with vector instructions; nothing is left to the plain way at the end of an element row


## 2026-10-30
Test 9


## 2026-10-31
Test 10: the filler between a film's pictures is skipped in one go; a faster interpreter for the second processor; vertices behind the CPU's cache; the drawing thread is woken less often; the log names the vector programs


## 2026-11-01
Models: batches that lie unchanged in memory are transformed and lit by the GPU (PC side)


## 2026-11-01
Before the game fills memory with something new, what is still being drawn from there goes first; a bad list no longer spoils the next; a car's new colour is noticed


## 2026-11-01
Drawing thread: no divisions, whole pages of images at once, textures found by page, targets marked only where something was lost


## 2026-11-02
Test 12: the game waits only for images that are really still needed, reads the disc in the background, pictures come at a steady rate, no half-drawn picture on the screen, sound without holes


## 2026-11-02
The sound chip in two halves: what the program sees of it stays, the sound is made by a thread of its own


## 2026-11-03
Vector thread: lists are walked the quick way, batches are found, checked and placed with far less, strips by pattern and several to a message; the translation can be told what runs


## 2026-11-03
Test 14: pictures are shown at even intervals, the rate changes back only with something to spare, the GPU's time is measured, code that runs lies together


## 2026-11-03
Sound keeps its pitch when the game is too slow: short pieces are played twice instead of everything more slowly. Drawing: registers that get the same value again change nothing; more room for what is sent to the GPU


## 2026-11-04
The second processor's code translated ahead of time, checked against the interpreter; a plugin for the fourth core


## 2026-11-04
Test 15


## 2026-11-05
Planner: draws are collected per target, what is never seen is left out, halves are joined, alpha tests that cannot fail go, the blending unit where it does as well


## 2026-11-05
Test 16


## 2026-11-05
Test 17: drawing areas are few again, the two halves of an interlaced picture at their places, sound data goes to the sound thread in order, textures in the GPU's order with smaller versions


## 2026-11-06
Test 18: images over a target are taken over only as far down as it is drawn to (cones, cars in front, the mirror's sky kept the palette of something else); the second processor on a thread of its own


## 2026-11-07
Work towards test 19: places for film pictures come back whatever becomes of the game's lists (no more freezing); copying, clearing, locks, unpacking and a search natively; whole blocks of GS memory at once


## 2026-11-07
Test 19: the GPU's time counts for the picture rate, and is measured all the time; once, what of the large picture costs it how much


## 2026-11-08
Test 20: the GPU draws as many of the world's lines as it has the time for, so that races may reach 60 pictures a second


## 2026-11-09
Test 21: the log is written by a thread of its own; a steadier picture rate; a plugin that gives program code half of the shared cache


## 2026-11-09
Test 22: small pictures that go into others rest for one or three pictures; one pass less


## 2026-11-09
Test 23: what is drawn is worked out on one thread and told to the GPU on another


## 2026-11-09
Test 24: the cache plugin is gone; the emulator's stand-in programs take their vertices from the far end of the buffers


## 2026-11-10
Test 25: no more pictures with parts left out to measure them; what fewer lines save is not more than it is; 60 only with something in hand


## 2026-11-10
Test 26: the second processor and the sound chip catch up beside the game; small pictures that are drawn anew get a place of their own, so that the large one goes out once; usual rounding where pictures are worked out


## 2026-11-11
Test 27: the vector unit's thread follows the lists of a whole picture on its own; the game only says go and hears done


## 2026-11-12
Test 28: the race's pictures are put together beside the game, on the fourth core, with registers and memory of their own; a list that is being worked on is no reason to leave the next picture out


## 2026-11-12
Test 29: the helpers that translated code calls without saving anything lie in reach of all of it


## 2026-11-13
Test 30: what has been written to in frames without a picture reaches the third memory too


## 2026-11-14
Test 31: a whole picture is planned at once; small pictures lie side by side and are one scene for the GPU, smeared wheels are one draw instead of 22 scenes, the picture comes to the screen's size in one pass, windows are cut by tiles; images that share a place in a table stay known


## 2026-11-14
Test 32: small pictures that were not used for long make room for others


## 2026-11-14
Test 33: quick pixel programs (one multiply and add), speed test of the GPU in the log


## 2026-11-15
Work of GT4's own that is done natively: registers, pieces of models, what can be seen; the ring without divisions


## 2026-11-15
The vector thread's way through the lists, shorter


## 2026-11-15
The drawing thread's way shorter: states remembered, palettes known, pages marked at once


## 2026-11-15
Test 34


## 2026-11-15
Passes over the whole picture folded into what they matter for; nothing is blended that need not be


## 2026-11-15
The range of alpha of strips


## 2026-11-16
Softening in one look, wheels with something before them, depths not wanted for ever, fewer scenes


## 2026-11-16
Cars in menus are drawn once, not four times


## 2026-11-16
Test 35


## 2026-11-16
Lists are read where the picture is put together; only what is different is carried over


## 2026-11-16
Test 36: the small threads may use every core


## 2026-11-17
A wheel's line through the course written anew


## 2026-11-17
A picture laid over itself half a line further on is no repeat


## 2026-11-18
The road's shine is added once for every pixel; a reflection may lie on something a little further back; programs for all tracks


## 2026-11-19
What buildings and rails reflect of everything around them is worked out by the GPU


## 2026-11-19
The PC's backends have the new look too


## 2026-11-19
Pieces of the same strip are put together where they are told


## 2026-11-19
A loop of its own for what most of a list is: the program for the last batch and the next batch


## 2026-11-20
What has not been written to since is not looked at again: a number for every KB of the game's memory


## 2026-11-20
A loaded palette is only said to be there; palettes known by place and content


## 2026-11-20
Test 37


## 2026-11-21
Materials are kept without the place they are drawn to; textures and palettes have numbers; palettes are known by what is in them


## 2026-11-21
Palettes may begin at any block


## 2026-11-22
The GPU is not told again what stays the same: numbers in buffers of ours, textures as they were, programs at a glance; what telling costs, for the log


## 2026-11-22
Draws on whole lines of the cache, images take over pages at once


## 2026-11-22
Register packets and the ring the short way


## 2026-11-22
Less to divide and to call on the drawing thread


## 2026-11-22
Test 38


## 2026-11-23
Licence tests, races and missions of the GT mode: their files are decoded with the PS2's own arithmetic


## 2026-11-24
Test 41: blending programs of the Vita had a fixed alpha in them (squares instead of text); quick programs are compared with the exact ones at the start; L+R+triangle: another way of drawing


## 2026-11-25
Test 42: a list that leads nowhere is left out and told about, calls to nowhere return, no memory for a message is no end; lists of a picture only in their own buffer; carrying over by two threads; a better estimate for 60 pictures


## 2026-11-26
Test 43: the cars' physics by two threads, notes for every 256 bytes instead of every KB, whoever is quickest helps with carrying over, no waiting for the second processor when it is late, native looks for a voice; the log says what becomes of a picture for every frame and how much each thread runs


## 2026-11-26
The cars' sounds on the second thread while the game goes on; touch.py: what can run beside what


## 2026-11-27
Test 44


## 2026-11-27
Test 45: a timeline of all threads in the log, sound chip and second processor on the second and third core only


## 2026-11-28
Test 46: the next picture begins before the blank is waited for


## 2026-11-28
The sound chip: the inner loops by hand, blocks decoded in one go, voices nobody can hear are not mixed


## 2026-11-28
The second processor: cheaper planning of the voices, longer steps, the running thread is not searched for


## 2026-11-29
Test 47


## 2026-11-29
The log has a thread and a file of its own, also for what the library prints; test programs: the timeline, matrices of models


## 2026-11-29
Test 48: a small picture that nobody looks at keeps no place, running out of places does no harm, numbers of the planner's own never reach the GPU


## 2026-11-30
Test 49: once a film is over, pictures' lists are followed beside the game again (one film made all that came later slower by some 7 ms a frame)


## 2026-11-30
Test 50: what goes to the screen is drawn with all 448 lines


## 2026-12-01
Test 51: pictures in between: with a picture for every second blank, the last one is drawn once more from where the eye and the cars are a frame later


## 2026-12-02
Test 52: the last step of a race's picture: one look and a formula instead of five; fewer lines in small steps and never for letters; old small pictures make room


## 2026-12-03
Test 53: pictures in between do not stand in the way of real ones, go to the screen right behind their own, rest when pictures come late, and can be switched off


## 2026-12-04
Test 54: in pictures in between the cars were where they had been a frame before, and so they jumped to and fro thirty times a second: now they are where they are by then; the log says for how many blanks each picture was to be seen


## 2026-12-05
Test 55: the list of the cars by their places is only written where it changes, and by one thread: the cars' sounds and the game met there after a race that was won, and the picture went round in circles (the stop at FINISH); a picture that loses its way is left out; pictures of a race are shown a blank earlier, pictures in between are made exactly where the game has none of its own, and 60 comes back sooner


## 2026-12-06
Test 56: the lamps are asked for at one time; the two buffers of what is to be seen change places after a picture was left out (no more black when the game mixes in the one before); palettes of which only a part was sent; a ready-made memory card, written block by block beside the game; the GPU's time without what it still does for the picture before


## 2026-12-06
Test 57: the name for the new card is written through the real address of the game's memory (outside of the game's code the register for it holds something else)


## 2026-12-06
Test 58: the still picture that the menus have for every course is put together by the film's thread and sent in one piece instead of 1120


## 2026-12-07
Test 59: letters left of their box are no longer lost (bit patterns that are no numbers to NEON in the main processor's small vector programs), infinite constants become finite ones; every kind of race is a race (GT Mode: pictures beside the game and in between); the store of models lets the oldest ones go; pictures that leave out only their last line are complete, so the means of four pictures in GT Mode's menus are found


## 2026-12-08
Test 60: no more freeze when a race is left from its pause menu (the number of a picture that belongs to no known frame any more is forgotten, and the same number twice is no reason to count through all the others); the second processor and the sound chip look for a core with room when they are woken up, and never take the one that draws


## 2026-12-08
The model of the Vita's processor builds again with today's code


## 2026-12-09
Test 61: the store of models still lets the old ones go after a long evening (how long ago something was drawn counts, not which of two numbers that go round is the larger one), is emptied while something new is being loaded, and is looked through by pages of the game's memory instead of all of it whenever something is written there; frames that get no picture leave out the whole routine for an empty one and no longer wait until the vector unit is through with the last; no pictures in between when most of one was worked out by the processor


## 2026-12-11
Test 62: in a race every frame gets a picture unless the game falls behind: then one is left out and the GPU makes one in between in its place, instead of going back to every second one for seconds; the second processor never again pushes aside what puts the picture together (on the fourth core): when all are taken it goes to the game's, which waits for that picture anyway; in between ones pause for three seconds at most


## 2026-12-12
Test 63: the line of finished pictures before the screen stays short: where some have been left out those behind them move up, and when it is too long all the same one is not shown (it only ever grew, filled up after one slow moment and then kept a race at 30 to 45 pictures a second, with everybody at a half of what they can do); pictures that wait for the screen do not count as being late; never two left out in a row in a race, since one in between can only stand for one; every second picture only when a thread needs more than 27 ms for one


## 2026-12-12
Test 64: frames without a picture no longer go through as empty ones, lamps cost the GPU less, four sets of buffers


## 2026-12-13
Test 65: pictures in between in 1080i as well


## 2026-12-14
Test 66: rally crowds on the GPU, one pass less behind dust, menus read their texts natively, the blank is not held up by loading, first start with the name menu


## 2026-12-14
Measuring which pieces of a picture nobody sees (PS2_HIDDEN, PS2_HIDDEN_SKIP)


## 2026-12-14
Test 67: pieces of models that are turned away from the eye are not drawn


## 2026-12-15
Test 68: dust, smoke and rays of lamps are hidden by what is before them; less drawn while there is too much to do; small pictures share scenes though their places are apart; lists are told to the GPU from where they are; the cars' helper goes where there is time


## 2026-12-16
Test 69 (GT4-GXM): starts like a game: no choice at the start, the numbers only with L + R + triangle, a loading picture, nothing measured unless the numbers are on


## 2026-12-16
Package 69b: the bubble's page has a new revision, so that the system takes its pictures


## 2026-12-17
The sun: its light is as strong as GT4 asks for (it was twice that), answers about lamps are not read from places that have become something else, and by day the light follows softly


## 2026-12-18
Test 70: the sun does not blink any more; who made it and with what while it loads, for five seconds or until a button is pressed; a page of its own with a button of its own


## 2026-12-19
Test 71: the bubble's page is GT4's own title screen with a button like the ones in its menus; white on black while it loads: made by Karlo, and whom he thanks


