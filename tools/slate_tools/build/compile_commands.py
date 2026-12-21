# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""Decode compiler database entries without assigning build policy."""
from pathlib import Path
from slate_tools.build import command_line


def compile_arguments(entry: dict) -> list[str]:
    if "arguments" in entry:
        return [str(value) for value in entry["arguments"]]
    return command_line.split_command_line(str(entry["command"]))


def entry_compiler_and_flags(entry: dict) -> tuple[str, list[str]]:
    arguments = compile_arguments(entry)
    if not arguments:
        raise RuntimeError("empty compiler invocation in compile_commands.json")
    compiler = arguments[0]
    flags: list[str] = []
    skip_next = False
    source_name = Path(entry["file"]).name.lower()
    options_with_value = {"-o", "-mf", "-mt", "-mq"}
    for argument in arguments[1:]:
        if skip_next:
            skip_next = False
            continue
        if argument in options_with_value:
            skip_next = True
            continue
        if argument in ("-c", "-md"):
            continue
        if Path(argument).name.lower() == source_name:
            continue
        flags.append(argument)
    return compiler, flags


def object_path(entry: dict) -> Path:
    arguments = compile_arguments(entry)
    try:
        output_index = arguments.index("-o")
        output = Path(arguments[output_index + 1])
    except (ValueError, IndexError) as error:
        raise RuntimeError(f"could not find object output path for {entry['file']}") from error
    if not output.is_absolute():
        output = Path(entry["directory"]) / output
    return output
