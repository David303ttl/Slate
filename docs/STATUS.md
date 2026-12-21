# Slate status

Current results and open items. Contracts: [specifications](architecture/specifications/). Budgets: [resource envelope](architecture/specifications/platform/f405-resource-envelope.md).

## Qualified

Host tests, Normal and Timing builds and Timing R5 pass for: shared USB banks, Slate Manager, TOOLS Setup and System Config, step conditions and loop clock, LINEAR length and Euclidean velocity, Program randomizer, Preset Morph, MORPH modulation destination, Drive types, FM, Kick, source-control destinations, bank names.

## R5 Timing budgets

USB MIDI `measure-runtime` 18/18 and panel bank naming: producer 60,327 of 127,904 cycles, foreground 13,123 of 16,800, stack high water 7,240 of 16,384 B. 0 deadline misses, foreground overruns or audio faults.

| Workload | Peak cycles | Limit |
| --- | ---: | ---: |
| Dual SUB, 8 routes, Drive 100% on both, highest type | 79,312 | 96,000 |
| FM W021/SUB, maximum rate, dual internal LINEAR | 90,908 | 121,508 |
| Four WT fades, full modulation, A31/SUB | 116,626 | 121,508 |
| Kick/FM `cascade`, full modulation | 120,603 | 121,508 |
| Kick/FM `row_fade` cascade, Drive 100% on both, highest type | 120,029 | 121,508 |
| Kick/FM default waveforms, `--fm-row-fade` cascade, Drive 100% FOLD, full modulation (baseline / USB NRPN) | 114,394 / 118,564 | 121,508 |
| FM/Kick `row_fade` `trio_drive`, Drive 100% FOLD, full modulation (baseline / USB NRPN) | 118,713 / 120,387 | 121,508 |
| Kick/Kick, full modulation | 90,916 | 121,508 |
| Kick/Wavetable, full modulation | 86,568 | 121,508 |
| Foreground, Project load and INIT | 16,586 | 16,800 |
| Foreground, FM qualification | 16,566 | 16,800 |
| Foreground, panel edits with held notes and all routes active | 16,294 | 16,800 |

Slack: SRAM1 8,824 B Normal / 5,376 B Timing; SRAM2 344 B; CCM 656 B Normal / 80 B Timing. Timing Flash 949,887 of 983,040 B (33,153 B free).

