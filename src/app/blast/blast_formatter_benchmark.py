#!/usr/bin/env python3
# ===========================================================================
#
#                            PUBLIC DOMAIN NOTICE
#               National Center for Biotechnology Information
#
#  This software/database is a "United States Government Work" under the
#  terms of the United States Copyright Act.  It was written as part of
#  the author's official duties as a United States Government employee and
#  thus cannot be copyrighted.  This software/database is freely available
#  to the public for use. The National Library of Medicine and the U.S.
#  Government have not placed any restriction on its use or reproduction.
#
#  Although all reasonable efforts have been taken to ensure the accuracy
#  and reliability of the software and data, the NLM and the U.S.
#  Government do not and cannot warrant the performance or results that
#  may be obtained by using this software or data. The NLM and the U.S.
#  Government disclaim all warranties, express or implied, including
#  warranties of performance, merchantability or fitness for any particular
#  purpose.
#
#  Please cite the author in any work or product based on this material.
#
# ===========================================================================
"""Compare blast_formatter sequence retrieval through local, remote, and PSG loaders."""

import argparse
import csv
import hashlib
import os
import resource
import shlex
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from datetime import datetime, timezone
from pathlib import Path


CASES = ("local", "remote", "genbank")
CONFIG_KEYS = (
    "BLASTDB",
    "NCBI",
    "NCBI_CONFIG__BLAST__BLASTDB",
    "NCBI_CONFIG__BLAST__DATA_LOADERS",
    "GENBANK_LOADER_PSG",
    "PSG_LOADER_MAX_POOL_THREADS",
    "PRE_FETCH_SEQS_LIMIT",
    "BLAST_USAGE_REPORT",
)


def case_environment(name, empty_blastdb, local_blastdb=None):
    env = os.environ.copy()
    env["BLAST_USAGE_REPORT"] = "false"
    env["PRE_FETCH_SEQS_LIMIT"] = str(2**31 - 1)
    env["NCBI_CONFIG__BLAST__DATA_LOADERS"] = (
        "genbank" if name == "genbank" else "blastdb"
    )
    if name == "local":
        if local_blastdb:
            env["BLASTDB"] = local_blastdb
    else:
        env["BLASTDB"] = empty_blastdb
    if name == "genbank":
        env["GENBANK_LOADER_PSG"] = "yes"
    return env


def command_text(command):
    return " ".join(shlex.quote(str(argument)) for argument in command)


def print_configuration(case, env):
    print("Configuration for {}:".format(case), file=sys.stderr)
    for name in CONFIG_KEYS:
        print("  {}={}".format(name, repr(env[name]) if name in env else "<unset>"),
              file=sys.stderr)


def run_timed(command, env, verbose=False):
    if verbose:
        print("$ " + command_text(command), file=sys.stderr)
    before = resource.getrusage(resource.RUSAGE_CHILDREN)
    start = time.perf_counter()
    result = subprocess.run(command, env=env)
    wall = time.perf_counter() - start
    after = resource.getrusage(resource.RUSAGE_CHILDREN)
    if result.returncode:
        raise RuntimeError("command failed with exit code {}: {}".format(
            result.returncode, command_text(command)))
    return wall, after.ru_utime - before.ru_utime, after.ru_stime - before.ru_stime


def find_blastdbcmd(formatter, requested):
    if requested:
        return requested
    sibling = Path(formatter).resolve().with_name("blastdbcmd")
    return str(sibling) if sibling.exists() else shutil.which("blastdbcmd")


def sha256_file(path):
    digest = hashlib.sha256()
    with open(path, "rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def check_local_database(args, env):
    blastdbcmd = find_blastdbcmd(args.formatter, args.blastdbcmd)
    if not blastdbcmd:
        raise RuntimeError("blastdbcmd is required to verify the local database")
    command = [blastdbcmd, "-db", args.database, "-info"]
    if args.verbose:
        print("$ " + command_text(command), file=sys.stderr)
    result = subprocess.run(
        command,
        env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
    if result.returncode:
        raise RuntimeError("local BLAST database {!r} is unavailable: {}".format(
            args.database, result.stderr.strip()))


def parse_args():
    parser = argparse.ArgumentParser(
        description="Benchmark blast_formatter with each sequence data source.",
        epilog=(
            "Example (development or P2): %(prog)s --formatter ./blast_formatter "
            "--baseline-formatter /usr/bin/blast_formatter --archive results.asn "
            "--database nt --local-blastdb /blast/db/blast"
        ))
    parser.add_argument("--formatter", required=True,
                        help="blast_formatter executable to test")
    parser.add_argument("--baseline-formatter",
                        help="also benchmark an unmodified blast_formatter")
    input_group = parser.add_mutually_exclusive_group(required=True)
    input_group.add_argument("--archive",
                             help="BLAST archive (outfmt 11) used for every case")
    input_group.add_argument("--rid", help="BLAST request ID used for every case")
    parser.add_argument("--database",
                        help="results database; required for the local case")
    parser.add_argument("--local-blastdb",
                        help="local BLASTDB path; omit to use BLASTDB or .ncbirc")
    parser.add_argument("--blastdbcmd",
                        help="blastdbcmd used to verify the local database")
    parser.add_argument("--cases", nargs="+", choices=CASES, default=CASES)
    parser.add_argument("--runs", type=int, default=3)
    parser.add_argument("--warmups", type=int, default=1)
    parser.add_argument("--outfmt", default="0")
    parser.add_argument("--output-dir", type=Path,
                        help="retain formatter output for each case and run")
    parser.add_argument("--csv", type=argparse.FileType("w"), default=sys.stdout,
                        help="CSV destination (default: stdout)")
    parser.add_argument("--verbose", action="store_true",
                        help="show commands and retrieval configuration")
    args = parser.parse_args()
    if "local" in args.cases and not args.database:
        parser.error("--database is required for the local case")
    if args.runs < 1 or args.warmups < 0:
        parser.error("--runs must be positive and --warmups cannot be negative")
    return args


def main():
    args = parse_args()
    formatters = [("candidate", args.formatter)]
    if args.baseline_formatter:
        formatters.append(("baseline", args.baseline_formatter))
    formatters = [
        (name, shutil.which(path) or str(Path(path).resolve()))
        for name, path in formatters
    ]
    for _, formatter in formatters:
        if not Path(formatter).is_file():
            raise RuntimeError("formatter does not exist: " + formatter)

    if args.archive:
        archive = str(Path(args.archive).resolve())
        if not Path(archive).is_file():
            raise RuntimeError("archive does not exist: " + archive)
        input_args = ["-archive", archive]
    else:
        input_args = ["-rid", args.rid]

    writer = csv.writer(args.csv)
    writer.writerow(("timestamp_utc", "host", "formatter", "case", "run",
                     "wall_seconds", "user_seconds", "system_seconds",
                     "output_bytes", "sha256"))
    timestamp = datetime.now(timezone.utc).isoformat()
    host = socket.gethostname()
    digests = {}

    if args.output_dir:
        args.output_dir.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix="blast_formatter_benchmark.") as work:
        empty_blastdb = os.path.join(work, "empty_blastdb")
        os.mkdir(empty_blastdb)
        for case in args.cases:
            env = case_environment(case, empty_blastdb, args.local_blastdb)
            if args.verbose:
                print_configuration(case, env)
            if case == "local":
                check_local_database(args, env)
            for formatter_name, formatter in formatters:
                print("Running {} {} loader benchmark".format(
                    formatter_name, case), file=sys.stderr)
                base_command = [formatter] + input_args + ["-outfmt", args.outfmt]
                for _ in range(args.warmups):
                    run_timed(base_command + ["-out", os.devnull], env,
                              args.verbose)
                for run in range(1, args.runs + 1):
                    prefix = formatter_name + "-" if len(formatters) > 1 else ""
                    filename = "{}{}-{}.out".format(prefix, case, run)
                    output = (args.output_dir / filename if args.output_dir
                              else Path(work) / filename)
                    if output.exists():
                        raise RuntimeError(
                            "refusing to overwrite output: " + str(output))
                    wall, user, system = run_timed(
                        base_command + ["-out", str(output)], env, args.verbose)
                    output_bytes = os.path.getsize(output)
                    digest = sha256_file(output)
                    if not args.output_dir:
                        os.unlink(output)
                    digests.setdefault((formatter_name, case), set()).add(digest)
                    writer.writerow((timestamp, host, formatter, case, run,
                                     "{:.6f}".format(wall),
                                     "{:.6f}".format(user),
                                     "{:.6f}".format(system), output_bytes, digest))
                    args.csv.flush()

    if len(set().union(*digests.values())) > 1:
        print("warning: formatted output differs between runs, loaders, or formatters",
              file=sys.stderr)
    if args.output_dir:
        print("Formatted output saved in " + str(args.output_dir), file=sys.stderr)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, RuntimeError) as error:
        print("error: " + str(error), file=sys.stderr)
        sys.exit(1)
