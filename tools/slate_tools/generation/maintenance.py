# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Closed bootloader-owned maintenance metadata and deterministic generation."""
import json
from pathlib import Path
import re
from slate_tools.common.licensing import licensed_artifacts
from slate_tools.common.generated_artifacts import synchronize
from slate_tools.common.paths import ROOT
from slate_tools.common.files import read_json
from slate_tools.common.text import ASCII_PRINTABLE_MINIMUM_CODEPOINT, ASCII_PRINTABLE_MAXIMUM_CODEPOINT
DIRECTORY=Path('firmware/generated/boot')
SCHEMA_VERSION=1
from slate_tools.generation import shared_contracts
DISPLAY_COLUMNS, DISPLAY_ROWS = shared_contracts.display_geometry()
TEXT_KEYS=('title','recovery','unavailable','invalid','release','rom_title','rom_question','rom_choice','rom_help','back','platform_error','drive_title','drive_wait','drive_help','drive_back',
           'firmware_title','firmware_select','firmware_install','firmware_empty','firmware_busy','firmware_error')
IDENTIFIER = re.compile(r'[a-z][a-z0-9_]*\Z')
REASON_IDS = tuple(row['id'] for row in read_json(ROOT / 'definitions/boot/maintenance.json')['reasons'])


def identity_catalog(rows, label):
    if not isinstance(rows, list) or not rows:
        raise ValueError(f'maintenance {label} catalog')
    identities = tuple(row.get('id') for row in rows)
    if (any(not isinstance(identity, str) or IDENTIFIER.fullmatch(identity) is None
            for identity in identities) or len(set(identities)) != len(identities)):
        raise ValueError(f'maintenance {label} identity')
    return identities

def render(data):
    if set(data)!= {'schema','actions','text','reasons'} or type(data['schema']) is not int or data['schema']!=SCHEMA_VERSION:
        raise ValueError('maintenance schema/fields')
    actions=data['actions']
    action_ids = identity_catalog(actions, 'action')
    for a in actions:
        if set(a)!={'id','label','available','confirmation','unavailable_label'} or type(a['available']) is not bool or type(a['confirmation']) is not bool: raise ValueError('maintenance action fields')
    if any(len(a['label'])>=DISPLAY_COLUMNS or len(a['unavailable_label'])>=DISPLAY_COLUMNS for a in actions): raise ValueError('maintenance menu label bounds')
    if not all(a['available'] and a['confirmation'] == (a['id'] == 'rom_dfu') for a in actions): raise ValueError('maintenance action authority')
    reason_ids = identity_catalog(data['reasons'], 'reason')
    if set(data['text'])!=set(TEXT_KEYS): raise ValueError('maintenance state metadata')
    if any(set(r)!={'id','label'} for r in data['reasons']): raise ValueError('maintenance reason fields')
    for text in [a[field] for a in actions for field in ('label','unavailable_label')]+list(data['text'].values())+[r['label'] for r in data['reasons']]:
        if not isinstance(text,str) or not text or len(text)>DISPLAY_COLUMNS or any(not ASCII_PRINTABLE_MINIMUM_CODEPOINT <= ord(c) <= ASCII_PRINTABLE_MAXIMUM_CODEPOINT for c in text): raise ValueError('maintenance text bounds')
    source='''/* Generated from definitions/boot/maintenance.json. Do not edit. */
#ifndef SLATE_GENERATED_MAINTENANCE_H
#define SLATE_GENERATED_MAINTENANCE_H
#include "display_geometry.h"
namespace slate {
'''
    source+='enum class MaintenanceAction : uint32_t { '+', '.join(action_ids)+' };\n'
    source+=f'constexpr uint32_t maintenance_action_count = {len(actions)};\n'
    source+='struct MaintenanceItem { MaintenanceAction action; const char* label; const char* unavailable_label; bool available; bool confirmation; };\n'
    source+='constexpr MaintenanceItem maintenance_items[maintenance_action_count] = {\n'
    for a in actions: source+=' {MaintenanceAction::'+a['id']+','+json.dumps(a['label'])+','+json.dumps(a['unavailable_label'])+','+str(a['available']).lower()+','+str(a['confirmation']).lower()+'},\n'
    source+='};\n'
    for name,text in data['text'].items(): source+=f'constexpr const char* maintenance_{name} = {json.dumps(text)};\n'
    source+=f'constexpr uint32_t maintenance_reason_count = {len(data["reasons"])};\n'
    source+='constexpr const char* maintenance_reasons[maintenance_reason_count] = {'+','.join(json.dumps(t['label']) for t in data['reasons'])+'};\n}\n#endif\n'
    reasons='/* Generated from definitions/boot/maintenance.json. Do not edit. */\n#ifndef SLATE_GENERATED_IMAGE_REASONS_H\n#define SLATE_GENERATED_IMAGE_REASONS_H\n#include <stdint.h>\nnamespace slate { enum class ImageReason : uint32_t { '+', '.join(reason_ids)+' }; }\n#endif\n'
    return licensed_artifacts({DIRECTORY/'maintenance.h':source.encode(),DIRECTORY/'image_reasons.h':reasons.encode()})

def generate(*,check=False,root=ROOT):
    data=read_json(ROOT/'definitions/boot/maintenance.json')
    shared_contracts.generate(root=root, check=check)
    return synchronize(root,DIRECTORY,render(data),check=check,error_type=ValueError,label='maintenance')
