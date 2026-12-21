# Engine MIDI controller map

Use the timbre receive channel on DIN or USB. One CC value is 7-bit. For NRPN send CC99/98 for the address, then CC6 for the value MSB and CC38 for fine data. Utility Base and Width require both data bytes. The shared filter owner resolves the coupled window.

Ranges below give native endpoints or stable choice codes. A numeric CC samples the panel grid across 0–127 unless marked native. Envelope times use the nonuniform envelope-time grid. Centered controls reach zero at 64. The NRPN column gives address MSB/LSB and value bits.

Engine ids are the `engine.selector.engine` choice, its NRPN value and the `EngineId` reported by live status and catalog replies.

| Engine | Id |
| --- | ---: |
| sub | 0 |
| acid | 1 |
| wavetable | 2 |
| fm | 3 |
| kick | 4 |

| CC | Engines | Field | CC values or range | NRPN MSB/LSB | Bits |
| ---: | --- | --- | --- | --- | ---: |
| 3 | kick | `engine.kick.body.hold` | 0…2 seconds | 65/6 | 14 |
| 3 | sub | `engine.sub.osc.sub_direct` | 0 OFF, 1 ON | 32/6 | 7 |
| 3 | wavetable | `engine.wt.osc2.frame` | 1…selected SINGLE bank frame count | 50/1 | 7 |
| 5 | fm | `engine.fm.articulation.portamento_time` | 0…5 seconds, native | 56/17 | 14 |
| 5 | kick | `engine.kick.slide_time` | 0…0.5 seconds | 64/4 | 14 |
| 5 | sub | `engine.sub.articulation.portamento_time` | 0…5 seconds, native | 32/11 | 14 |
| 5 | wavetable | `engine.wt.articulation.portamento_time` | 0…5 seconds, native | 48/9 | 14 |
| 7 | sub, acid, wavetable, fm, kick | `output.timbre_level` | -60…12 decibels, 64 = 0 | 0/1 | 14 |
| 9 | kick | `engine.kick.body.decay_curve` | -3…10 ratio, 64 = 0 | 65/8 | 14 |
| 9 | wavetable | `engine.wt.sub.level` | 0…1 normalized | 48/3 | 14 |
| 12 | kick | `engine.kick.body.wave` | 0 SINE, 1 TRI | 65/1 | 7 |
| 12 | wavetable | `engine.wt.sub.shape` | 0 SINE, 1 TRIANGLE, 2 SAW, 3 SQUARE | 48/4 | 7 |
| 13 | kick | `engine.kick.punch.wave` | 0 SINE, 1 TRI | 67/1 | 7 |
| 13 | wavetable | `engine.wt.sub.octave` | 0 OCT_MINUS_2, 1 OCT_MINUS_1, 2 OCT_0 | 48/5 | 7 |
| 14 | sub, acid, wavetable, fm, kick | `mod.lfo.1.rate` | 0.01…20 hertz | 6/0 | 14 |
| 15 | kick | `engine.kick.body.direct` | 0 ON, 1 OFF | 65/4 | 7 |
| 15 | wavetable | `engine.wt.sub.direct` | 0 OFF, 1 ON | 48/6 | 7 |
| 16 | kick | `engine.kick.body.hp_mode` | 0 OFF, 1 FIXED, 2 TRACK | 65/9 | 7 |
| 17 | kick | `engine.kick.body.hp_frequency` | 15…150 hertz | 65/10 | 14 |
| 18 | kick | `engine.kick.body.hp_ratio` | 0.25…1 normalized | 65/11 | 14 |
| 20 | fm | `engine.fm.op1.ratio` | 0 ratio_1_8, 1 ratio_1_7, 2 ratio_1_6, 3 ratio_2_11, 4 ratio_3_16, 5 ratio_1_5, 6 ratio_2_9, 7 ratio_1_4, 8 ratio_3_11, 9 ratio_2_7, 10 ratio_3_10, 11 ratio_5_16, 12 ratio_1_3, 13 ratio_4_11, 14 ratio_3_8, 15 ratio_2_5, 16 ratio_5_12, 17 ratio_3_7, 18 ratio_7_16, 19 ratio_4_9, 20 ratio_5_11, 21 ratio_1_2, 22 ratio_6_11, 23 ratio_5_9, 24 ratio_9_16, 25 ratio_4_7, 26 ratio_7_12, 27 ratio_3_5, 28 ratio_5_8, 29 ratio_7_11, 30 ratio_2_3, 31 ratio_11_16, 32 ratio_7_10, 33 ratio_5_7, 34 ratio_8_11, 35 ratio_3_4, 36 ratio_7_9, 37 ratio_4_5, 38 ratio_9_11, 39 ratio_5_6, 40 ratio_6_7, 41 ratio_7_8, 42 ratio_8_9, 43 ratio_9_10, 44 ratio_10_11, 45 ratio_11_12, 46 ratio_15_16, 47 ratio_1_1, 48 ratio_16_15, 49 ratio_14_13, 50 ratio_12_11, 51 ratio_11_10, 52 ratio_10_9, 53 ratio_9_8, 54 ratio_8_7, 55 ratio_15_13, 56 ratio_7_6, 57 ratio_13_11, 58 ratio_6_5, 59 ratio_11_9, 60 ratio_16_13, 61 ratio_5_4, 62 ratio_14_11, 63 ratio_9_7, 64 ratio_13_10, 65 ratio_4_3, 66 ratio_15_11, 67 ratio_11_8, 68 ratio_7_5, 69 ratio_sqrt2, 70 ratio_10_7, 71 ratio_13_9, 72 ratio_16_11, 73 ratio_3_2, 74 ratio_14_9, 75 ratio_11_7, 76 ratio_8_5, 77 ratio_phi, 78 ratio_5_3, 79 ratio_12_7, 80 ratio_sqrt3, 81 ratio_7_4, 82 ratio_16_9, 83 ratio_9_5, 84 ratio_11_6, 85 ratio_13_7, 86 ratio_15_8, 87 ratio_2_1, 88 ratio_15_7, 89 ratio_13_6, 90 ratio_11_5, 91 ratio_9_4, 92 ratio_16_7, 93 ratio_7_3, 94 ratio_12_5, 95 ratio_5_2, 96 ratio_13_5, 97 ratio_8_3, 98 ratio_11_4, 99 ratio_14_5, 100 ratio_3_1, 101 ratio_pi, 102 ratio_16_5, 103 ratio_13_4, 104 ratio_10_3, 105 ratio_7_2, 106 ratio_11_3, 107 ratio_15_4, 108 ratio_4_1, 109 ratio_13_3, 110 ratio_9_2, 111 ratio_14_3, 112 ratio_5_1, 113 ratio_16_3, 114 ratio_11_2, 115 ratio_6_1, 116 ratio_13_2, 117 ratio_7_1, 118 ratio_15_2, 119 ratio_8_1, 120 ratio_9_1, 121 ratio_10_1, 122 ratio_11_1, 123 ratio_12_1, 124 ratio_13_1, 125 ratio_14_1, 126 ratio_15_1, 127 ratio_16_1 | 57/1 | 7 |
| 20 | kick | `engine.kick.body.level` | 0…1 normalized | 65/0 | 14 |
| 20 | sub | `engine.sub.osc.noise_level` | 0…1 normalized | 32/7 | 14 |
| 20 | wavetable | `engine.wt.osc1.warp_mode` | 0 BEND, 1 MIRROR, 2 SYNC, 3 PWM, 4 QUANT | 49/8 | 7 |
| 21 | fm | `engine.fm.op2.ratio` | 0 ratio_1_8, 1 ratio_1_7, 2 ratio_1_6, 3 ratio_2_11, 4 ratio_3_16, 5 ratio_1_5, 6 ratio_2_9, 7 ratio_1_4, 8 ratio_3_11, 9 ratio_2_7, 10 ratio_3_10, 11 ratio_5_16, 12 ratio_1_3, 13 ratio_4_11, 14 ratio_3_8, 15 ratio_2_5, 16 ratio_5_12, 17 ratio_3_7, 18 ratio_7_16, 19 ratio_4_9, 20 ratio_5_11, 21 ratio_1_2, 22 ratio_6_11, 23 ratio_5_9, 24 ratio_9_16, 25 ratio_4_7, 26 ratio_7_12, 27 ratio_3_5, 28 ratio_5_8, 29 ratio_7_11, 30 ratio_2_3, 31 ratio_11_16, 32 ratio_7_10, 33 ratio_5_7, 34 ratio_8_11, 35 ratio_3_4, 36 ratio_7_9, 37 ratio_4_5, 38 ratio_9_11, 39 ratio_5_6, 40 ratio_6_7, 41 ratio_7_8, 42 ratio_8_9, 43 ratio_9_10, 44 ratio_10_11, 45 ratio_11_12, 46 ratio_15_16, 47 ratio_1_1, 48 ratio_16_15, 49 ratio_14_13, 50 ratio_12_11, 51 ratio_11_10, 52 ratio_10_9, 53 ratio_9_8, 54 ratio_8_7, 55 ratio_15_13, 56 ratio_7_6, 57 ratio_13_11, 58 ratio_6_5, 59 ratio_11_9, 60 ratio_16_13, 61 ratio_5_4, 62 ratio_14_11, 63 ratio_9_7, 64 ratio_13_10, 65 ratio_4_3, 66 ratio_15_11, 67 ratio_11_8, 68 ratio_7_5, 69 ratio_sqrt2, 70 ratio_10_7, 71 ratio_13_9, 72 ratio_16_11, 73 ratio_3_2, 74 ratio_14_9, 75 ratio_11_7, 76 ratio_8_5, 77 ratio_phi, 78 ratio_5_3, 79 ratio_12_7, 80 ratio_sqrt3, 81 ratio_7_4, 82 ratio_16_9, 83 ratio_9_5, 84 ratio_11_6, 85 ratio_13_7, 86 ratio_15_8, 87 ratio_2_1, 88 ratio_15_7, 89 ratio_13_6, 90 ratio_11_5, 91 ratio_9_4, 92 ratio_16_7, 93 ratio_7_3, 94 ratio_12_5, 95 ratio_5_2, 96 ratio_13_5, 97 ratio_8_3, 98 ratio_11_4, 99 ratio_14_5, 100 ratio_3_1, 101 ratio_pi, 102 ratio_16_5, 103 ratio_13_4, 104 ratio_10_3, 105 ratio_7_2, 106 ratio_11_3, 107 ratio_15_4, 108 ratio_4_1, 109 ratio_13_3, 110 ratio_9_2, 111 ratio_14_3, 112 ratio_5_1, 113 ratio_16_3, 114 ratio_11_2, 115 ratio_6_1, 116 ratio_13_2, 117 ratio_7_1, 118 ratio_15_2, 119 ratio_8_1, 120 ratio_9_1, 121 ratio_10_1, 122 ratio_11_1, 123 ratio_12_1, 124 ratio_13_1, 125 ratio_14_1, 126 ratio_15_1, 127 ratio_16_1 | 58/1 | 7 |
| 21 | kick | `engine.kick.punch.level` | 0…1 normalized | 67/0 | 14 |
| 21 | sub | `engine.sub.osc.pulse_level` | 0…1 normalized | 32/2 | 14 |
| 21 | wavetable | `engine.wt.osc2.warp_mode` | 0 BEND, 1 MIRROR, 2 SYNC, 3 PWM, 4 QUANT | 50/8 | 7 |
| 22 | fm | `engine.fm.op3.ratio` | 0 ratio_1_8, 1 ratio_1_7, 2 ratio_1_6, 3 ratio_2_11, 4 ratio_3_16, 5 ratio_1_5, 6 ratio_2_9, 7 ratio_1_4, 8 ratio_3_11, 9 ratio_2_7, 10 ratio_3_10, 11 ratio_5_16, 12 ratio_1_3, 13 ratio_4_11, 14 ratio_3_8, 15 ratio_2_5, 16 ratio_5_12, 17 ratio_3_7, 18 ratio_7_16, 19 ratio_4_9, 20 ratio_5_11, 21 ratio_1_2, 22 ratio_6_11, 23 ratio_5_9, 24 ratio_9_16, 25 ratio_4_7, 26 ratio_7_12, 27 ratio_3_5, 28 ratio_5_8, 29 ratio_7_11, 30 ratio_2_3, 31 ratio_11_16, 32 ratio_7_10, 33 ratio_5_7, 34 ratio_8_11, 35 ratio_3_4, 36 ratio_7_9, 37 ratio_4_5, 38 ratio_9_11, 39 ratio_5_6, 40 ratio_6_7, 41 ratio_7_8, 42 ratio_8_9, 43 ratio_9_10, 44 ratio_10_11, 45 ratio_11_12, 46 ratio_15_16, 47 ratio_1_1, 48 ratio_16_15, 49 ratio_14_13, 50 ratio_12_11, 51 ratio_11_10, 52 ratio_10_9, 53 ratio_9_8, 54 ratio_8_7, 55 ratio_15_13, 56 ratio_7_6, 57 ratio_13_11, 58 ratio_6_5, 59 ratio_11_9, 60 ratio_16_13, 61 ratio_5_4, 62 ratio_14_11, 63 ratio_9_7, 64 ratio_13_10, 65 ratio_4_3, 66 ratio_15_11, 67 ratio_11_8, 68 ratio_7_5, 69 ratio_sqrt2, 70 ratio_10_7, 71 ratio_13_9, 72 ratio_16_11, 73 ratio_3_2, 74 ratio_14_9, 75 ratio_11_7, 76 ratio_8_5, 77 ratio_phi, 78 ratio_5_3, 79 ratio_12_7, 80 ratio_sqrt3, 81 ratio_7_4, 82 ratio_16_9, 83 ratio_9_5, 84 ratio_11_6, 85 ratio_13_7, 86 ratio_15_8, 87 ratio_2_1, 88 ratio_15_7, 89 ratio_13_6, 90 ratio_11_5, 91 ratio_9_4, 92 ratio_16_7, 93 ratio_7_3, 94 ratio_12_5, 95 ratio_5_2, 96 ratio_13_5, 97 ratio_8_3, 98 ratio_11_4, 99 ratio_14_5, 100 ratio_3_1, 101 ratio_pi, 102 ratio_16_5, 103 ratio_13_4, 104 ratio_10_3, 105 ratio_7_2, 106 ratio_11_3, 107 ratio_15_4, 108 ratio_4_1, 109 ratio_13_3, 110 ratio_9_2, 111 ratio_14_3, 112 ratio_5_1, 113 ratio_16_3, 114 ratio_11_2, 115 ratio_6_1, 116 ratio_13_2, 117 ratio_7_1, 118 ratio_15_2, 119 ratio_8_1, 120 ratio_9_1, 121 ratio_10_1, 122 ratio_11_1, 123 ratio_12_1, 124 ratio_13_1, 125 ratio_14_1, 126 ratio_15_1, 127 ratio_16_1 | 59/1 | 7 |
| 22 | kick | `engine.kick.click.level` | 0…1 normalized | 68/0 | 14 |
| 22 | sub | `engine.sub.osc.pulse_width` | 0…1 normalized (0.05…0.95 normalized) | 32/3 | 14 |
| 22 | wavetable | `engine.wt.osc1.start_phase` | 0…1 normalized | 49/6 | 14 |
| 23 | fm | `engine.fm.op4.ratio` | 0 ratio_1_8, 1 ratio_1_7, 2 ratio_1_6, 3 ratio_2_11, 4 ratio_3_16, 5 ratio_1_5, 6 ratio_2_9, 7 ratio_1_4, 8 ratio_3_11, 9 ratio_2_7, 10 ratio_3_10, 11 ratio_5_16, 12 ratio_1_3, 13 ratio_4_11, 14 ratio_3_8, 15 ratio_2_5, 16 ratio_5_12, 17 ratio_3_7, 18 ratio_7_16, 19 ratio_4_9, 20 ratio_5_11, 21 ratio_1_2, 22 ratio_6_11, 23 ratio_5_9, 24 ratio_9_16, 25 ratio_4_7, 26 ratio_7_12, 27 ratio_3_5, 28 ratio_5_8, 29 ratio_7_11, 30 ratio_2_3, 31 ratio_11_16, 32 ratio_7_10, 33 ratio_5_7, 34 ratio_8_11, 35 ratio_3_4, 36 ratio_7_9, 37 ratio_4_5, 38 ratio_9_11, 39 ratio_5_6, 40 ratio_6_7, 41 ratio_7_8, 42 ratio_8_9, 43 ratio_9_10, 44 ratio_10_11, 45 ratio_11_12, 46 ratio_15_16, 47 ratio_1_1, 48 ratio_16_15, 49 ratio_14_13, 50 ratio_12_11, 51 ratio_11_10, 52 ratio_10_9, 53 ratio_9_8, 54 ratio_8_7, 55 ratio_15_13, 56 ratio_7_6, 57 ratio_13_11, 58 ratio_6_5, 59 ratio_11_9, 60 ratio_16_13, 61 ratio_5_4, 62 ratio_14_11, 63 ratio_9_7, 64 ratio_13_10, 65 ratio_4_3, 66 ratio_15_11, 67 ratio_11_8, 68 ratio_7_5, 69 ratio_sqrt2, 70 ratio_10_7, 71 ratio_13_9, 72 ratio_16_11, 73 ratio_3_2, 74 ratio_14_9, 75 ratio_11_7, 76 ratio_8_5, 77 ratio_phi, 78 ratio_5_3, 79 ratio_12_7, 80 ratio_sqrt3, 81 ratio_7_4, 82 ratio_16_9, 83 ratio_9_5, 84 ratio_11_6, 85 ratio_13_7, 86 ratio_15_8, 87 ratio_2_1, 88 ratio_15_7, 89 ratio_13_6, 90 ratio_11_5, 91 ratio_9_4, 92 ratio_16_7, 93 ratio_7_3, 94 ratio_12_5, 95 ratio_5_2, 96 ratio_13_5, 97 ratio_8_3, 98 ratio_11_4, 99 ratio_14_5, 100 ratio_3_1, 101 ratio_pi, 102 ratio_16_5, 103 ratio_13_4, 104 ratio_10_3, 105 ratio_7_2, 106 ratio_11_3, 107 ratio_15_4, 108 ratio_4_1, 109 ratio_13_3, 110 ratio_9_2, 111 ratio_14_3, 112 ratio_5_1, 113 ratio_16_3, 114 ratio_11_2, 115 ratio_6_1, 116 ratio_13_2, 117 ratio_7_1, 118 ratio_15_2, 119 ratio_8_1, 120 ratio_9_1, 121 ratio_10_1, 122 ratio_11_1, 123 ratio_12_1, 124 ratio_13_1, 125 ratio_14_1, 126 ratio_15_1, 127 ratio_16_1 | 60/1 | 7 |
| 23 | kick | `engine.kick.click.tone` | 300…12000 hertz | 68/5 | 14 |
| 23 | sub | `engine.sub.osc.register` | 0 REGISTER_16, 1 REGISTER_8, 2 REGISTER_4, 3 REGISTER_2 | 32/0 | 7 |
| 23 | wavetable | `engine.wt.osc2.start_phase` | 0…1 normalized | 50/6 | 14 |
| 24 | fm | `engine.fm.algorithm` | 0 additive, 1 pairs, 2 trio_plus_one, 3 fan_out, 4 two_by_two, 5 serial, 6 branch_merge, 7 second_fork, 8 dual_inject, 9 inject_merge, 10 inject_fork, 11 side_merge, 12 triple_merge, 13 merge_bypass, 14 shortcut, 15 diamond, 16 hybrid_diamond, 17 root_bypass, 18 root_merge, 19 multi_bypass, 20 cross_cascade, 21 cross_merge, 22 dual_cross, 23 wide_cascade, 24 wide_merge, 25 full_matrix, 26 mutual, 27 inner_loop, 28 full_loop, 29 dual_mutual, 30 cascade, 31 loop_fork, 32 loop_merge, 33 trio_drive | 56/0 | 7 |
| 24 | kick | `engine.kick.sweep.depth` | 0…96 semitones | 66/0 | 14 |
| 24 | sub | `engine.sub.osc.saw_level` | 0…1 normalized | 32/1 | 14 |
| 24 | wavetable | `engine.wt.osc1.phase_warp` | -1…1 normalized, 64 = 0 | 49/7 | 14 |
| 25 | fm | `engine.fm.feedback` | -12…12 bipolar, 64 = 0 | 56/1 | 14 |
| 25 | kick | `engine.kick.sweep.settle` | 0.001…1 seconds | 66/3 | 14 |
| 25 | sub | `engine.sub.osc.sub_level` | 0…1 normalized | 32/4 | 14 |
| 25 | wavetable | `engine.wt.osc2.phase_warp` | -1…1 normalized, 64 = 0 | 50/7 | 14 |
| 26 | kick | `engine.kick.punch.decay` | 0.01…4 seconds | 67/5 | 14 |
| 26 | sub | `engine.sub.osc.sub_shape` | 0 SUB_1OCT, 1 SUB_2OCT, 2 SUB_2OCT_NARROW, 3 SINE_1OCT, 4 SINE_2OCT | 32/5 | 7 |
| 26 | wavetable | `engine.wt.ring_mod` | 0…1 normalized | 48/2 | 14 |
| 27 | fm | `engine.fm.pitch.bend_range` | 0…24 semitones | 56/18 | 7 |
| 27 | kick | `engine.kick.body.decay` | 0.03…10 seconds | 65/7 | 14 |
| 27 | sub | `engine.sub.pitch.bend_range` | 0…24 semitones | 32/8 | 7 |
| 27 | wavetable | `engine.wt.pitch.bend_range` | 0…24 semitones | 48/10 | 7 |
| 28 | sub, wavetable, kick | `engine.sub.velocity.vca_depth` | -1…1 bipolar, 64 = 0 | 0/4 | 14 |
| 29 | sub, wavetable, fm, kick | `engine.sub.velocity.vcf_depth` | -1…1 bipolar, 64 = 0 | 0/5 | 14 |
| 30 | kick | `engine.kick.punch.attack` | 0…0.1 seconds | 67/4 | 14 |
| 30 | sub, acid, wavetable | `env.amp.sustain_ramp.target` | 0…1 normalized | 2/2 | 14 |
| 31 | sub, acid, wavetable, fm, kick | `env.filter.amount` | -1…1 bipolar, 64 = 0 | 3/0 | 14 |
| 65 | fm | `engine.fm.articulation.portamento_mode` | 0–63 OFF, 64–127 ON | 56/16 | 7 |
| 65 | sub | `engine.sub.articulation.portamento_mode` | 0–63 OFF, 64–127 ON | 32/10 | 7 |
| 65 | wavetable | `engine.wt.articulation.portamento_mode` | 0–63 OFF, 64–127 ON | 48/8 | 7 |
| 68 | fm | `engine.fm.articulation.transition` | 0–63 RETRIGGER, 64–127 LEGATO | 56/15 | 7 |
| 68 | sub | `engine.sub.articulation.transition` | 0–63 RETRIGGER, 64–127 LEGATO | 32/9 | 7 |
| 68 | wavetable | `engine.wt.articulation.transition` | 0–63 RETRIGGER, 64–127 LEGATO | 48/7 | 7 |
| 71 | sub, acid, wavetable, fm, kick | `filter.synthesis.lowpass.resonance` | 0…1 normalized | 1/1 | 14 |
| 72 | sub, acid, wavetable | `env.amp.release.duration` | 0…16 seconds | 2/3 | 14 |
| 73 | kick | `engine.kick.body.attack` | 0…0.5 seconds | 65/5 | 14 |
| 73 | sub, acid, wavetable | `env.amp.attack.duration` | 0…16 seconds | 2/0 | 14 |
| 74 | sub, acid, wavetable, fm, kick | `filter.synthesis.lowpass.cutoff` | 0…1 normalized (20…18900 Hz, log) | 1/0 | 14 |
| 75 | kick | `engine.kick.click.decay` | 0.0005…0.2 seconds | 68/9 | 14 |
| 75 | sub, acid, wavetable | `env.amp.decay.duration` | 0…16 seconds | 2/1 | 14 |
| 76 | sub, acid, wavetable, fm, kick | `filter.synthesis.lowpass.type` | 0 CLEAN12, 1 LADDER24, 2 MS20, 3 DIODE18 | 1/3 | 7 |
| 77 | sub, acid, wavetable, fm, kick | `filter.synthesis.lowpass.drive` | 0…1 normalized | 1/4 | 14 |
| 78 | sub, acid, wavetable, fm, kick | `filter.synthesis.lowpass.bass_comp` | 0 OFF, 1 ON | 1/6 | 7 |
| 79 | sub, acid, wavetable, fm, kick | `filter.synthesis.lowpass.drive_type` | 0 SOFT, 1 WARM, 2 HARD, 3 FUZZ, 4 FOLD, 5 SQUARE | 1/5 | 7 |
| 80 | sub, acid, wavetable, fm, kick | `env.filter.attack.duration` | 0…16 seconds | 3/1 | 14 |
| 81 | sub, acid, wavetable, fm, kick | `env.filter.decay.duration` | 0…16 seconds | 3/2 | 14 |
| 82 | sub, acid, wavetable, fm, kick | `env.filter.release.duration` | 0…16 seconds | 3/4 | 14 |
| 83 | sub, acid, wavetable, fm, kick | `env.filter.sustain_ramp.target` | 0…1 normalized | 3/3 | 14 |
| 86 | wavetable | `engine.wt.osc1.frame` | 1…selected SINGLE bank frame count | 49/1 | 7 |
| 89 | sub, acid, wavetable, fm, kick | `accent.level` | 0…12 decibels | 0/2 | 7 |
| 90 | sub, acid, wavetable, fm, kick | `engine.sub.velocity.curve` | -1…1 bipolar, 64 = 0 | 0/6 | 14 |
| 102 | fm | `engine.fm.articulation.portamento_mode` | 0 OFF, 1 ON, 2 AUTO | 56/16 | 7 |
| 102 | kick | `engine.kick.tuning_mode` | 0 NOTE, 1 HZ, 2 KEYS | 64/0 | 7 |
| 102 | sub | `engine.sub.articulation.portamento_mode` | 0 OFF, 1 ON, 2 AUTO | 32/10 | 7 |
| 102 | wavetable | `engine.wt.articulation.portamento_mode` | 0 OFF, 1 ON, 2 AUTO | 48/8 | 7 |
| 103 | sub, acid, wavetable, fm, kick | `filter.synthesis.lowpass.track` | -1…1 bipolar, 64 = 0 | 1/2 | 14 |
| 104 | sub, wavetable, fm, kick | `filter.utility.base` | 0…1 normalized (20…18900 Hz, log) | 1/7 | 14 |
| 105 | sub, wavetable, fm, kick | `filter.utility.width` | 0…1 normalized (20…18900 Hz, log) | 1/8 | 14 |
| 106 | sub, acid, wavetable, fm, kick | `morph.amount` | 0…1 normalized | 17/1 | 14 |
| 107 | sub, acid, wavetable, fm, kick | `accent.filter` | 0…1 normalized | 0/3 | 14 |
| 108 | acid | `engine.acid.osc.waveform` | 0 saw, 1 square | 40/0 | 7 |
| 108 | kick | `engine.kick.sweep.drop` | 0.0002…0.1 seconds | 66/1 | 14 |
| 108 | wavetable | `engine.wt.fm.ratio` | 0 free, 1 ratio_1_4, 2 ratio_1_2, 3 ratio_1_1, 4 ratio_3_2, 5 ratio_2_1, 6 ratio_3_1, 7 ratio_4_1, 8 ratio_8_1 | 48/0 | 7 |
| 109 | acid | `engine.acid.slide.time` | 0…0.5 seconds | 40/1 | 14 |
| 109 | kick | `engine.kick.sweep.knee` | 0…1 normalized | 66/2 | 7 |
| 109 | wavetable | `engine.wt.fm.depth` | -8…8 normalized, 64 = 0 | 48/1 | 14 |
| 110 | sub, acid, wavetable, fm, kick | `engine.selector.engine` | 0 sub, 1 acid, 2 wavetable, 3 fm, 4 kick | 0/0 | 7 |
| 112 | kick | `engine.kick.tune_note` | 24…60 count | 64/1 | 7 |
| 112 | wavetable | `engine.wt.osc1.position` | 0…1 MORPH position | 49/2 | 14 |
| 113 | kick | `engine.kick.punch.shape` | 0…1 normalized | 67/3 | 14 |
| 113 | wavetable | `engine.wt.osc1.level` | 0…1 normalized | 49/3 | 14 |
| 114 | kick | `engine.kick.click.balance` | 0…1 normalized | 68/2 | 14 |
| 114 | wavetable | `engine.wt.osc1.tuning` | -24…24 semitones, 64 = 0 | 49/4 | 7 |
| 115 | kick | `engine.kick.body.harmonics` | 0…1 normalized | 65/2 | 14 |
| 115 | wavetable | `engine.wt.osc1.fine_tuning` | -100…100 cents, 64 = 0 | 49/5 | 14 |
| 116 | kick | `engine.kick.sweep.curve` | -3…6 ratio, 64 = 0 | 66/4 | 7 |
| 116 | wavetable | `engine.wt.osc2.position` | 0…1 MORPH position | 50/2 | 14 |
| 117 | kick | `engine.kick.click.noise` | 0 FIX, 1 VARY | 68/4 | 7 |
| 117 | wavetable | `engine.wt.osc2.level` | 0…1 normalized | 50/3 | 14 |
| 118 | kick | `engine.kick.click.hp` | 0…12000 hertz | 68/7 | 14 |
| 118 | wavetable | `engine.wt.osc2.tuning` | -24…24 semitones, 64 = 0 | 50/4 | 7 |
| 119 | kick | `engine.kick.body.phase_align` | 0 ON, 1 OFF | 65/3 | 7 |
| 119 | wavetable | `engine.wt.osc2.fine_tuning` | -100…100 cents, 64 = 0 | 50/5 | 14 |

Wavetable bank numbers use paired high and low CCs. The high CC value is 0 or 1 and sets bank bit 7. The following low CC supplies bits 0 through 6. Another message on the same input and channel discards an incomplete pair.
CC85 then CC111 selects `engine.wt.osc1.bank` as an absolute global bank number.
CC87 then CC33 selects `engine.wt.osc2.bank` as an absolute global bank number.
