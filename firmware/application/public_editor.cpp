/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "public_editor.h"
#include "byte_order.h"
#include "editor_catalog.h"
#include "elapsed_time.h"
#include "fat32.h"
#include "parameter_controls.h"
#include "preset_codec.h"
#include "preset_morph.h"
#include "synthesis_runtime.h"
#include "wave_bank_work.h"
#include "wavetable_residency.h"
#include <cstring>

namespace slate {
using namespace public_sysex;
namespace {
constexpr uint8_t reads_per_slice = 6;
bool write_reply(public_sysex::Reply& reply, uint32_t parameter, slate_parameter_value value, uint8_t base = 0) {
    if (!slate_parameter_validate(parameter, value)) { reply.status = Status::rejected; return false; }
    const auto codec = preset::scalar_codec(slate_parameters[parameter].type);
    auto* scalar = reply.body + base;
    scalar[scalar_record_codec_offset] = static_cast<uint8_t>(codec);
    scalar[scalar_record_length_offset] =
        preset::encode_scalar(parameter, codec, value, scalar + scalar_record_value_offset);
    if (!scalar[scalar_record_length_offset]) { reply.status = Status::rejected; return false; }
    reply.size = base + scalar_header_bytes + scalar[scalar_record_length_offset];
    return true;
}

uint32_t companion_value_bits(const PreparedControls& controls, uint32_t parameter) {
    uint32_t companion = SLATE_PARAMETER_COUNT;
    if (parameter == SLATE_PARAMETER_FILTER_UTILITY_BASE) companion = SLATE_PARAMETER_FILTER_UTILITY_WIDTH;
    else if (parameter == SLATE_PARAMETER_FILTER_UTILITY_WIDTH) companion = SLATE_PARAMETER_FILTER_UTILITY_BASE;
    else return 0;
    const auto* field = control_parameter(controls, companion);
    if (field == nullptr) return 0;
    uint32_t bits = 0;
    std::memcpy(&bits, &field->continuous, sizeof(bits));
    return bits;
}

uint32_t current_companion_value_bits(const PublicEditor::Context& ctx, uint8_t timbre, uint32_t parameter) {
    const auto* active = ctx.synthesis.active_controls(timbre);
    return active == nullptr ? 0 : companion_value_bits(ctx.morph.editable_view(timbre, *active), parameter);
}

bool read_parameter(const PublicEditor::Context& ctx, Target target, uint32_t parameter, uint16_t index,
                    slate_parameter_value& value) {
    const auto& synthesis = ctx.synthesis;
    const auto& descriptor = slate_parameters[parameter];
    if (descriptor.midi_scope == SLATE_PARAMETER_MIDI_SCOPE_GLOBAL)
        return target == Target::shared && synthesis.transport().read_setting(parameter, value);
    if (target != Target::a && target != Target::b) return false;
    const auto timbre = timbre_for(target);
    if (parameter == SLATE_PARAMETER_MORPH_AMOUNT) {
        value.continuous = ctx.morph.target(timbre);
        return true;
    }
    if (descriptor.midi_scope == SLATE_PARAMETER_MIDI_SCOPE_PERFORMANCE) {
        if (descriptor.nrpn_index_domain == SLATE_PARAMETER_NRPN_INDEX_DOMAIN_ACID_SLOT ||
            descriptor.nrpn_index_domain == SLATE_PARAMETER_NRPN_INDEX_DOMAIN_ACID_PITCH_CELL ||
            descriptor.nrpn_index_domain == SLATE_PARAMETER_NRPN_INDEX_DOMAIN_ACID_TIME_CELL) {
            const auto* resident = synthesis.acid_resident(timbre);
            if (resident == nullptr) return false;
            const auto pitch_stride = descriptor.nrpn_index_slot_stride;
            if (pitch_stride == 0) return false;
            const auto slot = descriptor.nrpn_index_domain == SLATE_PARAMETER_NRPN_INDEX_DOMAIN_ACID_SLOT ?
                index : static_cast<uint16_t>(index / pitch_stride);
            const auto position = static_cast<uint16_t>(index % pitch_stride);
            if (slot >= acid_working_pattern_slot_count) return false;
            const auto& pattern = resident->payloads[slot];
            if (descriptor.nrpn_index_domain == SLATE_PARAMETER_NRPN_INDEX_DOMAIN_ACID_SLOT) {
                value.discrete = parameter == SLATE_PARAMETER_ACID_LENGTH ? pattern.length :
                                 parameter == SLATE_PARAMETER_ACID_METER ? pattern.meter : pattern.grid;
                return parameter == SLATE_PARAMETER_ACID_LENGTH || parameter == SLATE_PARAMETER_ACID_METER ||
                       parameter == SLATE_PARAMETER_ACID_GRID;
            }
            if (descriptor.nrpn_index_domain == SLATE_PARAMETER_NRPN_INDEX_DOMAIN_ACID_PITCH_CELL) {
                const auto packed = pattern.pitch[position];
                value.discrete = parameter == SLATE_PARAMETER_ACID_PITCH_NOTE ? packed & acid_pitch_note_mask :
                    parameter == SLATE_PARAMETER_ACID_PITCH_OCTAVE ?
                        (packed >> acid_pitch_octave_shift) & acid_pitch_octave_mask :
                    parameter == SLATE_PARAMETER_ACID_PITCH_ACCENT ?
                        (packed >> acid_pitch_accent_shift) & acid_pitch_boolean_mask :
                    (packed >> acid_pitch_slide_shift) & acid_pitch_boolean_mask;
                return parameter == SLATE_PARAMETER_ACID_PITCH_NOTE ||
                       parameter == SLATE_PARAMETER_ACID_PITCH_OCTAVE ||
                       parameter == SLATE_PARAMETER_ACID_PITCH_ACCENT ||
                       parameter == SLATE_PARAMETER_ACID_PITCH_SLIDE;
            }
            value.discrete = parameter == SLATE_PARAMETER_ACID_TIME_KIND ? packed_step_kind(pattern.timing[position]) :
                                                                          packed_step_condition(pattern.timing[position]);
            return parameter == SLATE_PARAMETER_ACID_TIME_KIND || parameter == SLATE_PARAMETER_ACID_TIME_CONDITION;
        }
        if (descriptor.nrpn_index_domain == SLATE_PARAMETER_NRPN_INDEX_DOMAIN_EUCLIDEAN_CELL) {
            EuclideanSettings settings{};
            if (index >= euclidean_step_capacity || !synthesis.sequencer().euclidean_settings(timbre, settings))
                return false;
            value.discrete = parameter == SLATE_PARAMETER_EUCLIDEAN_STEP_VELOCITY ? settings.velocities[index] :
                                                                                    settings.conditions[index];
            return true;
        }
        if (descriptor.nrpn_span == 1) return synthesis.read_performance_setting(timbre, parameter, value);
        if (descriptor.nrpn_index_domain != SLATE_PARAMETER_NRPN_INDEX_DOMAIN_LINEAR_CELL) return false;
        const auto* phrase = synthesis.sequencer().accepted_phrase(timbre);
        if (!phrase || index >= phrase->length) return false;
        return SequencerRuntime::read_step_field(phrase->steps[index], parameter, value);
    }
    if (descriptor.operation == SLATE_PARAMETER_OPERATION_ENGINE_SELECTION)
        return synthesis.engine_selection(timbre, value);
    if (ctx.morph.active_for_audio(timbre) &&
        ctx.morph.read_authored_parameter(timbre, parameter, value))
        return true;
    const auto* current = control_parameter(ctx.morph.editable_view(timbre, *synthesis.active_controls(timbre)),
                                            parameter);
    if (!current) return false;
    value = *current;
    return true;
}

struct ScalarAddress {
    const editor_catalog::Scalar* scalar{};
    uint32_t parameter{};
    uint16_t index{};
    bool device() const { return scalar != nullptr && scalar->scope == editor_catalog::ScalarScope::device; }
};

bool resolve_address(uint16_t address, slate_midi_port port, Target target, ScalarAddress& out) {
    out.scalar = editor_catalog::find_scalar(address);
    if (out.scalar != nullptr) {
        out.parameter = out.scalar->parameter;
        return port == SLATE_MIDI_USB &&
               (out.device() ? target == Target::device : target == Target::a || target == Target::b);
    }
    return slate_parameter_nrpn_binding(address, &out.parameter, &out.index) &&
           slate_parameters[out.parameter].midi_public_editor;
}

bool setting(PublicEditor::Context& ctx, uint8_t timbre, uint32_t parameter, slate_parameter_value& value, bool write,
             uint32_t now) {
    if (parameter == SLATE_PARAMETER_OUTPUT_MASTER_GAIN) {
        if (!write) value.continuous = ctx.synthesis.master_gain_decibels();
        return !write || ctx.synthesis.set_master_gain_decibels(value.continuous);
    }
    return write ? ctx.settings.write(timbre, parameter, value, now) : ctx.settings.read(timbre, parameter, value);
}

bool read_address(PublicEditor::Context& ctx, const ScalarAddress& address, Target target,
                  slate_parameter_value& value, uint32_t now) {
    if (address.scalar == nullptr) return read_parameter(ctx, target, address.parameter, address.index, value);
    return setting(ctx, address.device() ? preset::shared_target : timbre_for(target), address.parameter, value,
                   false, now);
}
}

bool PublicEditor::read(const Request& request, Reply& reply, uint32_t now, Context& ctx) {
    const auto target = request.message.target;
    const uint32_t requested = request.size / parameter_address_bytes;
    if (request.message.sequence) { reply.status = Status::sequence; return true; }
    if (request.size % parameter_address_bytes != 0 || requested == 0 || requested > parameter_read_max_count) {
        reply.status = Status::invalid;
        return true;
    }
    static_assert(parameter_read_reply_entries_offset + scalar_reply_bytes <= inline_reply_bytes);
    if (!request.resumed) {
        read_reply_ = {};
        read_reply_.size = parameter_read_reply_entries_offset;
    }
    const auto fits = [this] { return read_reply_.size + scalar_reply_bytes <= inline_reply_bytes; };
    uint8_t count = read_reply_.body[parameter_read_reply_count_offset];
    for (uint8_t slice = 0; slice < reads_per_slice && count < requested && fits(); ++slice, ++count) {
        const auto address = static_cast<uint16_t>(
            load_le(request.body + count * parameter_address_bytes, sizeof(uint16_t)));
        ScalarAddress resolved;
        slate_parameter_value value{};
        const bool readable = resolve_address(address, request.source.port, target, resolved) &&
                              read_address(ctx, resolved, target, value, now);
        const uint16_t entry = read_reply_.size;
        if (!readable || !write_reply(read_reply_, resolved.parameter, value, static_cast<uint8_t>(entry))) {
            read_reply_.body[entry + scalar_record_codec_offset] = 0;
            read_reply_.body[entry + scalar_record_length_offset] = 0;
            read_reply_.size = static_cast<uint16_t>(entry + scalar_header_bytes);
        }
    }
    read_reply_.body[parameter_read_reply_count_offset] = count;
    if (count < requested && fits()) return false;
    read_reply_.status = Status::ok;
    reply = read_reply_;
    return true;
}

void PublicEditor::cancel_bank_edit(Context& ctx) {
    bool cancelled = false;
    (void)ctx.bank_work.cancel_loading_edit(ctx.synthesis, ctx.residency, ctx.storage, &cancelled);
    if (cancelled) ctx.preset_operation.mark_status_dirty();
}

void PublicEditor::retire_source(slate_midi_port port, uint16_t groups, bool discontinuity, Context& ctx) {
    if (active() && source_.port == port &&
        (phase_ == Phase::resolve || phase_ == Phase::stage || phase_ == Phase::load) &&
        (discontinuity || (groups & editor_group))) {
        if (phase_ == Phase::load) cancel_bank_edit(ctx);
        phase_ = Phase::idle;
    }
}

void PublicEditor::renew_source(const slate_midi_capture_epoch (&before)[SLATE_MIDI_PORT_COUNT],
                                const MidiInputBoundary& boundary) {
    const auto port = static_cast<uint8_t>(source_.port);
    if (port < SLATE_MIDI_PORT_COUNT && source_.generation == before[port].generation)
        source_.generation = boundary.generations[port];
}

void PublicEditor::begin(const Request& request, uint8_t timbre, uint32_t parameter,
                         slate_parameter_value value, Phase phase, uint32_t now, const Context& ctx) {
    mutation_ = PublicMidi::Mutation::of(request);
    source_ = request.source;
    timbre_ = timbre;
    parameter_ = static_cast<uint16_t>(parameter);
    value_ = value;
    companion_bits_ = current_companion_value_bits(ctx, timbre, parameter);
    staged_ = now;
    busy_sent_ = false;
    phase_ = phase;
}

bool PublicEditor::confirm_engine_switch(const Request& request, uint8_t timbre, slate_parameter_value choice,
                                         uint32_t now, Context& ctx, Reply& reply) {
    const auto st = ctx.synthesis.engine_change(timbre, choice, true);
    if (st == ControlStageStatus::prepare_pending) {
        begin(request, timbre, SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE, choice, Phase::stage, now, ctx);
        return false;
    }
    reply.status = st == ControlStageStatus::unchanged ? Status::ok : Status::rejected;
    return true;
}

bool PublicEditor::write(const Request& request, Reply& reply, uint32_t now, Context& ctx) {
    auto& midi = ctx.public_midi;
    const auto [id, sequence, command, target] = request.message;
    const auto respond = [&reply](Status status) { reply.status = status; return true; };
    if (sequence) return respond(Status::sequence);
    const auto* body = request.body;
    const auto address = load_le(body + parameter_write_request_address_offset, sizeof(uint16_t));
    const auto guard_a = load_le(body + parameter_write_request_guard_a_offset, sizeof(uint32_t));
    const auto guard_b = load_le(body + parameter_write_request_guard_b_offset, sizeof(uint32_t));
    const bool guarded = guard_a != 0 || guard_b != 0;
    constexpr uint8_t write_base = parameter_write_reply_codec_offset;
    slate_parameter_value value{};
    ScalarAddress resolved;
    if (!resolve_address(static_cast<uint16_t>(address), request.source.port, target, resolved))
        return respond(Status::unsupported);
    const auto* scalar = resolved.scalar;
    const bool device_scalar = resolved.device();
    const uint32_t parameter = resolved.parameter;
    const uint16_t index = resolved.index;
    const auto& descriptor = slate_parameters[parameter];
    const auto timbre = target == Target::a || target == Target::b ? timbre_for(target) : uint8_t{0};
    const auto setting_timbre = device_scalar ? preset::shared_target : timbre;
    const auto scope = descriptor.midi_scope;
    const bool linear_cell = descriptor.nrpn_index_domain == SLATE_PARAMETER_NRPN_INDEX_DOMAIN_LINEAR_CELL;
    const bool euclidean_cell = descriptor.nrpn_index_domain == SLATE_PARAMETER_NRPN_INDEX_DOMAIN_EUCLIDEAN_CELL;
    const bool acid_field = descriptor.nrpn_index_domain == SLATE_PARAMETER_NRPN_INDEX_DOMAIN_ACID_SLOT ||
                            descriptor.nrpn_index_domain == SLATE_PARAMETER_NRPN_INDEX_DOMAIN_ACID_PITCH_CELL ||
                            descriptor.nrpn_index_domain == SLATE_PARAMETER_NRPN_INDEX_DOMAIN_ACID_TIME_CELL;
    const bool readable = read_address(ctx, resolved, target, value, now);
    // Unguarded automation drops a field the active engine does not have instead of failing the stream.
    if (!readable) {
        if (guarded || scalar != nullptr) return respond(Status::unsupported);
    }
    auto& session = midi.session(request.source, now);
    if (active())
        return respond(source_ == request.source && mutation_.message.transaction == id &&
                       !mutation_.matches(request) ? Status::sequence : Status::busy);
    if (!PublicMidi::admits(session, id)) return respond(Status::sequence);
    const auto activity = ctx.activity.current();
    if (!StorageArbiter::admits(StorageClass::pattern_launch, activity)) return respond(Status::busy);
    const auto codec = preset::scalar_codec(descriptor.type);
    const auto length = body[parameter_write_request_length_offset];
    if (body[parameter_write_request_codec_offset] != static_cast<uint8_t>(codec) ||
        request.size != parameter_write_request_value_offset + length ||
        !preset::decode_scalar(parameter, codec, body + parameter_write_request_value_offset, length, value))
        return respond(Status::invalid);
    // Interactive guards name the observed owner state: the sound's incarnation, the LINEAR phrase, the ACID
    // working slot or the configuration revision. (0, 0) writes against whatever is current.
    uint32_t phrase_identity = ctx.synthesis.sequencer().phrase_identity(timbre);
    PatternRevision acid_revision{};
    if (acid_field && readable) {
        const auto stride = descriptor.nrpn_index_slot_stride;
        const auto slot = stride == 0 ? acid_working_pattern_slot_count : index / stride;
        if (slot >= acid_working_pattern_slot_count ||
            !ctx.synthesis.acid_slot_revision(timbre, static_cast<uint8_t>(slot), acid_revision))
            return respond(Status::unsupported);
        if (guarded && (acid_revision.incarnation != guard_a || acid_revision.revision != guard_b))
            return respond(Status::rejected);
    } else if (guarded) {
        const uint32_t expected = scalar != nullptr || scope == SLATE_PARAMETER_MIDI_SCOPE_GLOBAL ? ctx.config_revision :
                                  linear_cell ? phrase_identity : ctx.synthesis.sound_incarnation(timbre);
        if (guard_a != expected || guard_b != 0) return respond(Status::rejected);
    }
    if (!readable) {
        reply.body[parameter_write_reply_flags_offset] = 0;
        reply.body[parameter_write_reply_codec_offset] = static_cast<uint8_t>(codec);
        reply.body[parameter_write_reply_length_offset] = 0;
        reply.size = parameter_write_reply_value_offset;
        midi.commit(session, request, reply, now);
        return true;
    }
    if (scope == SLATE_PARAMETER_MIDI_SCOPE_TIMBRE && scalar == nullptr &&
        (activity.bank_edit || ctx.synthesis.sound_busy(timbre)))
        return respond(Status::busy);
    ctx.presets.retire_startup(ctx.finish);
    if (!source_allowed(ctx.midi, ctx.midi_tx, request.source, editor_group)) return false;
    const auto defer = [&](Phase phase) {
        begin(request, timbre, parameter, value, phase, now, ctx);
        return false;
    };
    bool adopted = false;
    bool coupled_changed = false;
    const auto& published = *ctx.synthesis.active_controls(timbre);
    if (scalar == nullptr && scope == SLATE_PARAMETER_MIDI_SCOPE_TIMBRE &&
        !bank_enables(engine_bank_fields(published.modulation.engine_id), published.prepared, parameter)) {
    } else if (scalar != nullptr) {
        adopted = setting(ctx, setting_timbre, parameter, value, true, now) &&
                  setting(ctx, setting_timbre, parameter, value, false, now);
    } else if (scope == SLATE_PARAMETER_MIDI_SCOPE_TIMBRE) {
        if (descriptor.operation == SLATE_PARAMETER_OPERATION_ENGINE_SELECTION) {
            const auto result = ctx.synthesis.set_parameter(timbre, parameter, value);
            if (result == ControlStageStatus::confirmation_required) {
                if (request.source.port != SLATE_MIDI_USB) {
                    reply.status = Status::rejected;
                } else if (!StorageArbiter::admits(StorageClass::confirm_prompt,
                                                   ctx.activity.current())) {
                    return respond(Status::busy);
                } else {
                    const auto reason = ctx.synthesis.sequencer().capture_owner() == timbre ?
                        ConfirmReason::discard_capture : ConfirmReason::discard_sound;
                    ctx.preset_operation.open_engine_switch_confirm(
                        request.source, session.session_generation, reason, target,
                        ctx.synthesis.sound_incarnation(timbre), ctx.storage.epoch(),
                        ctx.synthesis.sound_revision(timbre),
                        ctx.synthesis.sequencer().capture_revision(timbre), value.discrete, now);
                    ctx.preset_operation.mark_status_dirty();
                    ctx.preset_operation.write_confirm_reply(reply);
                }
                midi.commit(session, request, reply, now);
                return true;
            }
            if (result == ControlStageStatus::prepare_pending) return defer(Phase::stage);
            adopted = result == ControlStageStatus::unchanged;
            if (adopted) adopted = read_parameter(ctx, target, parameter, index, value);
        } else if (ctx.morph.blending(timbre) &&
                   engine_bank_slot(published.modulation.engine_id, parameter) == no_engine_bank) {
            const uint32_t before_companion = current_companion_value_bits(ctx, timbre, parameter);
            const auto result = ctx.morph.edit_authored_parameter(timbre, parameter, value);
            adopted = result == ControlStageStatus::staged || result == ControlStageStatus::unchanged;
            if (adopted) {
                coupled_changed = current_companion_value_bits(ctx, timbre, parameter) != before_companion;
                ctx.preset_operation.mark_status_dirty();
                adopted = read_parameter(ctx, target, parameter, index, value);
            }
        } else {
            const bool needs_resolve = SynthesisRuntime::is_utility_parameter(parameter) ||
                                       parameter == SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL;
            return defer(needs_resolve ? Phase::resolve : Phase::stage);
        }
    } else {
        if (parameter == SLATE_PARAMETER_MORPH_AMOUNT) {
            (void)ctx.morph.set_target(timbre, value.continuous);
            adopted = true;
            ctx.preset_operation.mark_status_dirty();
        } else if (scope == SLATE_PARAMETER_MIDI_SCOPE_GLOBAL)
            adopted = ctx.synthesis.set_transport_setting(parameter, value, now);
        else if (linear_cell) {
            adopted = ctx.synthesis.edit_linear_step_field(timbre, index, phrase_identity, parameter, value);
            const auto* committed = ctx.synthesis.sequencer().committed_phrase(timbre);
            if (adopted && ctx.synthesis.sequencer().pending(timbre) && committed != nullptr &&
                index < committed->length) {
                const auto* accepted = ctx.synthesis.sequencer().accepted_phrase(timbre);
                if (accepted != nullptr && !(accepted->steps[index] == committed->steps[index]))
                    reply.status = Status::staged;
            }
        } else if (acid_field) {
            const auto position = descriptor.nrpn_index_slot_stride == 0 ? 0 :
                static_cast<uint8_t>(index % descriptor.nrpn_index_slot_stride);
            adopted = ctx.synthesis.edit_acid_pattern_field(timbre, acid_revision, position, parameter, value);
            PatternRevision after{};
            if (adopted && ctx.synthesis.acid_slot_revision(timbre, acid_revision.slot, after) &&
                after.revision != acid_revision.revision &&
                ctx.synthesis.acid_pending_class(timbre) != LinearPublication::none)
                reply.status = Status::staged;
        } else if (euclidean_cell) {
            adopted = index < euclidean_step_capacity &&
                      ctx.synthesis.edit_euclidean_step(timbre, static_cast<uint8_t>(index), parameter, value);
        } else if (descriptor.nrpn_span == 1)
            adopted = ctx.synthesis.set_linear_setting(timbre, parameter, value);
        if (adopted) adopted = read_parameter(ctx, target, parameter, index, value);
    }
    if (adopted && write_reply(reply, parameter, value, write_base))
        reply.body[parameter_write_reply_flags_offset] =
            coupled_changed ? static_cast<uint8_t>(parameter_write_reply_coupled_changed_mask) : 0;
    else reply.status = Status::rejected;
    midi.commit(session, request, reply, now);
    if (adopted) ctx.preset_operation.mark_status_dirty();
    return true;
}

bool PublicEditor::service(uint32_t now, Context& ctx) {
    if (!active()) return false;
    auto& midi = ctx.public_midi;
    const auto message = mutation_.message;
    const auto timbre = timbre_;
    const auto target = timbre == 0 ? Target::a : Target::b;
    const auto send_reply = [&](const Reply& reply) {
        return source_allowed(ctx.midi, ctx.midi_tx, source_, editor_group) &&
               ctx.public_midi.queue_reply(source_, editor_group, message, reply);
    };
    const auto answer = [&](Reply& reply) {
        if (message.command == Command::confirm_decision) reply.size = 0;
        midi.remember(source_, mutation_, reply, now);
        phase_ = Phase::idle;
        if (!busy_sent_) (void)send_reply(reply);
        return true;
    };
    if (phase_ == Phase::load) {
        if (ctx.bank_work.sysex_result() == FatStatus::pending) {
            if (busy_sent_ || !elapsed(now, staged_, reply_defer_timeout_us)) return false;
            return busy_sent_ = send_reply(Reply{Status::busy});
        }
        if (ctx.bank_work.sysex_result() != FatStatus::loaded) {
            Reply reply{Status::rejected};
            return answer(reply);
        }
        generation_ = ctx.synthesis.sound_revision(timbre);
        phase_ = Phase::waiting;
    }
    if (phase_ == Phase::resolve) {
        if (!source_allowed(ctx.midi, ctx.midi_tx, source_, editor_group)) {
            phase_ = Phase::idle;
            return true;
        }
        bool ready = false;
        if (SynthesisRuntime::is_utility_parameter(parameter_)) {
            UtilityFilterRequest req{};
            ready = ctx.synthesis.utility_request(timbre, parameter_, value_.continuous, req) &&
                    utility_.constrain(req);
        } else {
            ready = prepare_output_gain(parameter_, value_.continuous, level_);
        }
        if (!ready) {
            Reply reply{Status::rejected};
            midi.commit(midi.session(source_, now), source_, mutation_, reply, now);
            phase_ = Phase::idle;
            (void)send_reply(reply);
            return true;
        }
        phase_ = Phase::stage;
        return true;
    }
    if (phase_ == Phase::stage) {
        if (!source_allowed(ctx.midi, ctx.midi_tx, source_, editor_group)) {
            phase_ = Phase::idle;
            return true;
        }
        if (ctx.synthesis.sound_busy(timbre)) {
            if (elapsed(now, staged_, reply_defer_timeout_us)) {
                phase_ = Phase::idle;
                (void)send_reply(Reply{Status::busy});
                return true;
            }
            return false;
        }
        ControlStageStatus result = ControlStageStatus::invalid_value;
        if (slate_parameters[parameter_].operation == SLATE_PARAMETER_OPERATION_ENGINE_SELECTION) {
            result = ControlStageStatus::bank_unresolved;
        } else if (SynthesisRuntime::is_utility_parameter(parameter_)) {
            result = ctx.synthesis.set_parameter(timbre, parameter_, value_, &utility_);
        } else {
            const PreparedGain* level_ptr = parameter_ == SLATE_PARAMETER_OUTPUT_TIMBRE_LEVEL ?
                &level_ : nullptr;
            result = ctx.synthesis.set_parameter(timbre, parameter_, value_, nullptr, level_ptr, nullptr,
                                                 ctx.residency.stale_lanes(ctx.storage.epoch()));
        }
        if (result == ControlStageStatus::bank_unresolved) {
            if (ctx.presets.begin_bank_edit(ctx.bank_work, BankEditOwner::sysex, timbre, parameter_, value_, now, 0, {},
                                            ctx.activity, ctx.finish) == FatStatus::pending) {
                ctx.preset_operation.mark_status_dirty();
                midi.advance_transaction(midi.session(source_, now), message.transaction);
                phase_ = Phase::load;
                return true;
            }
            result = ControlStageStatus::bank_busy;
        }
        if (result == ControlStageStatus::bank_busy) {
            phase_ = Phase::idle;
            (void)send_reply(Reply{Status::busy});
            return true;
        }
        auto& session = midi.session(source_, now);
        midi.advance_transaction(session, message.transaction);
        if (result == ControlStageStatus::staged) {
            generation_ = ctx.synthesis.pending_sound_revision(timbre);
            phase_ = Phase::waiting;
            return true;
        }
        Reply reply{Status::rejected};
        slate_parameter_value value{};
        if (result == ControlStageStatus::unchanged &&
            read_parameter(ctx, target, parameter_, 0, value) &&
            write_reply(reply, parameter_, value, parameter_write_reply_codec_offset)) {
            reply.status = Status::ok;
            reply.body[parameter_write_reply_flags_offset] = 0;
        }
        midi.commit(session, source_, mutation_, reply, now);
        phase_ = Phase::idle;
        (void)send_reply(reply);
        return true;
    }
    if (ctx.synthesis.sound_busy(timbre)) {
        // A held publication answers BUSY once; the terminal receipt then serves the retry.
        if (!busy_sent_ && elapsed(now, staged_, reply_defer_timeout_us)) {
            busy_sent_ = send_reply(Reply{Status::busy});
            return busy_sent_;
        }
        return false;
    }
    Reply reply{Status::rejected};
    slate_parameter_value value{};
    const auto& active = *ctx.synthesis.active_controls(timbre);
    if (active.generation == generation_) {
        if (parameter_ == SLATE_PARAMETER_ENGINE_SELECTOR_ENGINE) {
            ctx.morph.sync_authored_from_snapshot(timbre, ctx.synthesis, true);
        } else if (slate_parameters[parameter_].midi_scope == SLATE_PARAMETER_MIDI_SCOPE_TIMBRE) {
            if (const auto* adopted_val = control_parameter(active.view(), parameter_))
                (void)ctx.morph.edit_authored_parameter(timbre, parameter_, *adopted_val);
            if (SynthesisRuntime::is_utility_parameter(parameter_))
                ctx.morph.sync_authored_utility(timbre, ctx.synthesis);
        }
    }
    if (active.generation == generation_ &&
        read_parameter(ctx, target, parameter_, 0, value) &&
        write_reply(reply, parameter_, value, parameter_write_reply_codec_offset)) {
        reply.status = Status::ok;
        reply.body[parameter_write_reply_flags_offset] =
            current_companion_value_bits(ctx, timbre, parameter_) != companion_bits_ ?
            static_cast<uint8_t>(parameter_write_reply_coupled_changed_mask) : 0;
        ctx.preset_operation.mark_status_dirty();
    }
    return answer(reply);
}
}
