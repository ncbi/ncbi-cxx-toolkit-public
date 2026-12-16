#!/usr/bin/env python3

import subprocess
import sys
from optparse import OptionParser

VERBOSE = False

def TwoMostSignificant(val):
    return int(float(f"{val:.2g}"))


parser = OptionParser(
    """
%prog [options]
""")

parser.add_option("-v", "--verbose",
                  action="store_true", dest="verbose", default=False,
                  help="be verbose (default: False)")
parser.add_option("--pid",
                  action="store", type="int", dest="pid", default=None,
                  help="pubseq_gateway pid to limit the query")

options, args = parser.parse_args()
if len(args) > 0:
    parser.print_help()
    sys.exit(1)

VERBOSE = options.verbose

TOO_LONG = [("lookup_lmdb_si2csi_too_long", ["CASSANDRA"]),
            ("lookup_lmdb_bioseq_info_too_long", ["CASSANDRA"]),
            ("lookup_lmdb_blob_prop_too_long", ["CASSANDRA"]),
            ("lookup_cass_si2csi_too_long", ["CASSANDRA"]),
            ("lookup_cass_bioseq_info_too_long", ["CASSANDRA"]),
            ("lookup_cass_blob_prop_too_long", ["CASSANDRA"]),
            ("retrieve_my_ncbi_too_long", None),
            ("error_retrieve_my_ncbi_too_long", None),
            ("resolution_lmdb_too_long", ["CASSANDRA"]),
            ("resolution_cass_too_long", ["CASSANDRA"]),
            ("resolution_error_too_long", ["CASSANDRA"]),
            ("resolution_not_found_too_long", ["CASSANDRA"]),
            ("resolution_found_too_long", ["CASSANDRA"]),
            ("resolution_found_in_cass_too_long", ["CASSANDRA"]),
            ("blob_retrieve_too_long", ["CASSANDRA", "WGS", "SNP", "CDD"]),
            ("na_retrieve_too_long", ["CASSANDRA", "SNP", "CDD"]),
            ("split_history_retrieve_too_long", ["CASSANDRA"]),
            ("public_comment_retrieve_too_long", ["CASSANDRA"]),
            ("acc_ver_hist_retrieve_too_long", ["CASSANDRA"]),
            ("ipg_resolve_retrieve_too_long", ["CASSANDRA"]),
            ("tse_chunk_retrieve_too_long", ["CASSANDRA", "WGS", "SNP"]),
            ("na_resolve_too_long", ["SNP", "CDD"]),
            ("cdd_na_resolve_and_retrieve_too_long", ["CDD"]),
            ("vdb_open_too_long", ["WGS", "SNP"]),
            ("snp_ptis_lookup_too_long", ["SNP"]),
            ("wgs_vdb_lookup_too_long", ["WGS"])
]

QUERY_YESTERDAY = "date between yesterday AND yesterday AND app=pubseq_gateway"
EXEC_TOO_LOG_GROUPS = "-group 'avg(exec_too_long)' -group 'median(exec_too_long, .50)' " \
                      "-group 'median(exec_too_long, .90)' -group 'median(exec_too_long, .95)' " \
                      "-group 'median(exec_too_long, .99)'"

EXEC_TOO_LONG_EXCLUDE = ["CDD - AccessionVersionHistoryRequest",
                         "CDD - BlobBySeqIdRequest",
                         "CDD - IPGResolveRequest",
                         "CDD - ResolveRequest",
                         "CDD - TSEChunkRequest",
                         "SNP - AccessionVersionHistoryRequest",
                         "SNP - BlobBySeqIdRequest",
                         "SNP - IPGResolveRequest",
                         "SNP - ResolveRequest",
                         "WGS - AccessionVersionHistoryRequest",
                         "WGS - AnnotationRequest",
                         "WGS - IPGResolveRequest"]

THRESHOLDS = {"CASSANDRA - AccessionVersionHistoryRequest": 50,
              "CASSANDRA - AnnotationRequest": 100,
              "CASSANDRA - BlobBySatSatKeyRequest": 20,
              "CASSANDRA - BlobBySeqIdRequest": 20,
              "CASSANDRA - IPGResolveRequest": 50,
              "CASSANDRA - ResolveRequest": 15,
              "CASSANDRA - TSEChunkRequest": 50,
              "CDD - AnnotationRequest": 300,
              "CDD - BlobBySatSatKeyRequest": 300,
              "SNP - AnnotationRequest": 100,
              "SNP - BlobBySatSatKeyRequest": 1000,
              "SNP - TSEChunkRequest": 1000,
              "WGS - BlobBySatSatKeyRequest": 2000,
              "WGS - BlobBySeqIdRequest": 2000,
              "WGS - ResolveRequest": 2000,
              "WGS - TSEChunkRequest": 2000,
              "acc_ver_hist_retrieve_too_long (CASSANDRA)": 10,
              "blob_retrieve_too_long (CASSANDRA)": 20,
              "blob_retrieve_too_long (CDD)": 300,
              "blob_retrieve_too_long (SNP)": 500,
              "blob_retrieve_too_long (WGS)": 500,
              "cdd_na_resolve_and_retrieve_too_long (CDD)": 300,
              "error_retrieve_my_ncbi_too_long": 32,
              "ipg_resolve_retrieve_too_long (CASSANDRA)": 10,
              "lookup_cass_bioseq_info_too_long (CASSANDRA)": 4,
              "lookup_cass_blob_prop_too_long (CASSANDRA)": 10,
              "lookup_cass_si2csi_too_long (CASSANDRA)": 4,
              "lookup_lmdb_bioseq_info_too_long (CASSANDRA)": 2,
              "lookup_lmdb_blob_prop_too_long (CASSANDRA)": 2,
              "lookup_lmdb_si2csi_too_long (CASSANDRA)": 2,
              "na_resolve_too_long (CDD)": 300,
              "na_resolve_too_long (SNP)": 100,
              "na_retrieve_too_long (CASSANDRA)": 10,
              "na_retrieve_too_long (CDD)": 300,
              "na_retrieve_too_long (SNP)": 500,
              "public_comment_retrieve_too_long (CASSANDRA)": 10,
              "resolution_cass_too_long (CASSANDRA)": 10,
              "resolution_error_too_long (CASSANDRA)": 10,
              "resolution_found_in_cass_too_long (CASSANDRA)": 10,
              "resolution_found_too_long (CASSANDRA)": 10,
              "resolution_lmdb_too_long (CASSANDRA)": 2,
              "resolution_not_found_too_long (CASSANDRA)": 10,
              "retrieve_my_ncbi_too_long": 32,
              "snp_ptis_lookup_too_long (SNP)": 50,
              "split_history_retrieve_too_long (CASSANDRA)": 10,
              "tse_chunk_retrieve_too_long (CASSANDRA)": 10,
              "tse_chunk_retrieve_too_long (SNP)": 500,
              "tse_chunk_retrieve_too_long (WGS)": 500,
              "vdb_open_too_long (SNP)": 1000,
              "vdb_open_too_long (WGS)": 1000,
              "wgs_vdb_lookup_too_long (WGS)": 1000}


# Total requests
REQ_PATHS = [("/ID/getblob", "BlobBySatSatKeyRequest"),
             ("/ID/get", "BlobBySeqIdRequest"),
             ("/ID/get_tse_chunk", "TSEChunkRequest"),
             ("/ID/resolve", "ResolveRequest"),
             ("/ID/get_na", "AnnotationRequest"),
             ("/ID/get_acc_ver_history", "AccessionVersionHistoryRequest"),
             ("/IPG/resolve", "IPGResolveRequest")]
summary = {}
for req_path, req_name in REQ_PATHS:
    query = f"{QUERY_YESTERDAY} AND " \
            f"request_path={req_path}"
    if options.pid is not None:
        query += f" AND pid={options.pid}"

    cmd_line = "applog_client -N applogdb " \
               f"-q '{query}'"
    if VERBOSE:
        print(f"Command line: {cmd_line}")

    result = subprocess.run(cmd_line, capture_output=True, text=True, shell=True, check=True)
    output = result.stdout

    reqs = None
    for line in output.splitlines():
        line = line.strip()
        # the line of interest is like '#matched 7,877,144 hits'
        if not line.startswith("#matched "):
            continue
        parts = line.split()
        if len(parts) != 3:
            print(f"Error parsing output for {cmd_line}\nThree parts are expected.")
        else:
            part = parts[1].replace(",", "")
            reqs = int(part)

    title = f"{req_path} ({req_name})"
    if reqs is not None:
        summary[title] = TwoMostSignificant(reqs)
    else:
        summary[title] = 0

col1_title, col2_title = "Req path (req name)", "# reqs"
w1, w2 = 58, 13

print("Total requests of type")
print("----------------------")
print(f"{col1_title:<{w1}} | {col2_title:<{w2}}")
print("-" * (w1 + w2 + 3))

for req in sorted(summary.keys()):
    print(f"{req:<{w1}} | {summary[req]:>{w2},}")



summary = {}
for processor_name in ["CASSANDRA", "WGS", "SNP", "CDD"]:
    for request_type in ["ResolveRequest", "BlobBySeqIdRequest", "BlobBySatSatKeyRequest",
                         "AnnotationRequest", "TSEChunkRequest", "AccessionVersionHistoryRequest",
                         "IPGResolveRequest"]:
        title = f"{processor_name} - {request_type}"
        if title in EXEC_TOO_LONG_EXCLUDE:
            continue

        query = f"{QUERY_YESTERDAY} AND " \
                f"processor={processor_name} AND request_type={request_type} AND " \
                "exec_too_long > 0"
        if options.pid is not None:
            query += f" AND pid={options.pid}"
        cmd_line = "applog_client -allow-multivalued-groups -N applogdb " \
                   f"-q '{query}' {EXEC_TOO_LOG_GROUPS}"
        if VERBOSE:
            print(f"Command line: {cmd_line}")

        result = subprocess.run(cmd_line, capture_output=True, text=True, shell=True, check=True)
        output = result.stdout

        # E.g.
        # #Executing query: date between yesterday AND yesterday and app=pubseq_gateway and ...
        # #matched 195 hits
        # #------------------------------------------------------------------------
        # #  Requests avg(...)
        # #-------------------------------------------
        #         195                           676388
        # 
        # #       195                           676388 Totals

        # or
        # #Executing query: date between yesterday AND yesterday and app=pubseq_gateway and ...
        # #matched 0 hits
        # #------------------------------------------------------------------------
        # #  Requests avg(...)
        # #----------------------------------------------

        # #         0                          No Values! Totals

        reqs = None
        avg_ms = None
        p50 = None
        p90 = None
        p95 = None
        p99 = None
        for line in output.splitlines():
            line = line.strip()
            if line.startswith('#'):
                continue
            if not line:
                continue

            # Here: line with 2 values in it, both integer
            values = line.split()
            if len(values) != 6:
                print(f"Error parsing output for {cmd_line}\nSix values are expected.")
            else:
                reqs = TwoMostSignificant(int(values[0]))
                avg_ms = TwoMostSignificant(round(float(values[1]) / 1000))
                p50 = TwoMostSignificant(round(float(values[2]) / 1000))
                p90 = TwoMostSignificant(round(float(values[3]) / 1000))
                p95 = TwoMostSignificant(round(float(values[4]) / 1000))
                p99 = TwoMostSignificant(round(float(values[5]) / 1000))

        if reqs is not None:
            summary[title] = (reqs, avg_ms, p50, p90, p95, p99)
        else:
            summary[title] = (0, 0, 0, 0, 0, 0)

col1_title, col2_title, col3_title, col4_title, col5_title, col6_title, col7_title, col8_title = "Proc - request", "# reqs", "threshold, ms", "exec avg, ms", "p50, ms", "p90, ms", "p95, ms", "p99, ms"
w1, w2, w3, w4, w5, w6, w7, w8 = 48, 10, 14, 14, 12, 12, 12, 12

print()
print()
print("Execution too long")
print("------------------")
print(f"{col1_title:<{w1}} | {col2_title:<{w2}} | {col3_title:>{w3}} | {col4_title:>{w4}} | {col5_title:>{w5}} | {col6_title:>{w6}} | {col7_title:>{w7}} | {col8_title:>{w8}}")
print("-" * (w1 + w2 + w3 + w4 + w5 + w6 + w7 + w8 + 21))

for op in sorted(summary.keys()):
    val1, val2, val3, val4, val5, val6 = summary[op]
    print(f"{op:<{w1}} | {val1:>{w2},} | {THRESHOLDS[op]:>{w3},} | {val2:>{w4},} | {val3:>{w5},} | {val4:>{w6},} | {val5:>{w7},} | {val6:>{w8},}")



OP_TOO_LONG_GROUPS = "-group 'median(op_too_long, .50)' " \
                     "-group 'median(op_too_long, .90)' -group 'median(op_too_long, .95)' " \
                     "-group 'median(op_too_long, .99)' -group 'median(op_too_long, .999)' " \
                     "-group 'median(op_too_long, .9999)'"
OP_TOO_LONG_QUERIES = {}

summary = {}
for op, processors in TOO_LONG:
    query = f"{QUERY_YESTERDAY} AND {op} > 0"
    if options.pid is not None:
        query += f" AND pid={options.pid}"

    cmd_line_begin = "applog_client -allow-multivalued-groups -N applogdb"

    cmd_lines = []
    if processors is None:
        cmd_lines.append([f"{cmd_line_begin} -q '{query}' -group 'avg({op})' {OP_TOO_LONG_GROUPS}", None])
    else:
        for processor_name in processors:
            proc_query = f"{query} AND processor={processor_name}"
            cmd_lines.append([f"{cmd_line_begin} -q '{proc_query}' -group 'avg({op})' {OP_TOO_LONG_GROUPS}", processor_name])

    for cmd_line, processor_name in cmd_lines:
        if VERBOSE:
            print(f"Command line: {cmd_line}")
        result = subprocess.run(cmd_line, capture_output=True, text=True, shell=True, check=True)
        output = result.stdout

        # E.g.
        # #Executing query: date between yesterday AND yesterday and app=pubseq_gateway and lookup_lmdb_si2csi_too_long>0
        # #matched 195 hits
        # #------------------------------------------------------------------------
        # #  Requests avg(lookup_lmdb_si2csi_too_long)
        # #-------------------------------------------
        #         195                           676388
        # 
        # #       195                           676388 Totals

        # or
        # #Executing query: date between yesterday AND yesterday and app=pubseq_gateway and lookup_lmdb_si2csi_too_longZZZ>0
        # #matched 0 hits
        # #------------------------------------------------------------------------
        # #  Requests avg(lookup_lmdb_si2csi_too_longZZZ)
        # #----------------------------------------------

        # #         0                          No Values! Totals

        reqs = None
        avg_ms = None
        p50 = None
        p90 = None
        p95 = None
        p99 = None
        p999 = None
        p9999 = None
        for line in output.splitlines():
            line = line.strip()
            if line.startswith('#'):
                continue
            if not line:
                continue

            # Here: line with 2 values in it, both integer
            values = line.split()
            if len(values) != 8:
                print(f"Error parsing output for {cmd_line}\n8 values are expected.")
            else:
                reqs = TwoMostSignificant(int(values[0]))
                avg_ms = TwoMostSignificant(round(float(values[1]) / 1000))
                p50 = TwoMostSignificant(round(float(values[2]) / 1000))
                p90 = TwoMostSignificant(round(float(values[3]) / 1000))
                p95 = TwoMostSignificant(round(float(values[4]) / 1000))
                p99 = TwoMostSignificant(round(float(values[5]) / 1000))
                p999 = TwoMostSignificant(round(float(values[6]) / 1000))
                p9999 = TwoMostSignificant(round(float(values[7]) / 1000))

        title = op
        if processor_name is not None:
            title += f" ({processor_name})"
        if reqs is not None:
            summary[title] = (reqs, avg_ms, p50, p90, p95, p99, p999, p9999)
        else:
            summary[title] = (0, 0, 0, 0, 0, 0, 0, 0)
        q = cmd_line.split('-q', 1)[1]
        q = q.split('-group', 1)[0]
        OP_TOO_LONG_QUERIES[title] = q


col1_title, col2_title, col3_title, col4_title, col5_title, col6_title, col7_title, col8_title, col9_title, col10_title = "Op", "# reqs", "threshold, ms", "op avg, ms", "p50, ms", "p90, ms", "p95, ms", "p99, ms", "p999, ms", "p9999, ms"
w1, w2, w3, w4, w5, w6, w7, w8, w9, w10 = 48, 10, 14, 14, 12, 12, 12, 12, 12, 12

print()
print()
print("Operation too long")
print("------------------")
print(f"{col1_title:<{w1}} | {col2_title:<{w2}} | {col3_title:>{w3}} | {col4_title:>{w4}} | {col5_title:>{w5}} | {col6_title:>{w6}} | {col7_title:>{w7}} | {col8_title:>{w8}} | {col9_title:>{w9}} | {col10_title:>{w10}}")
print("-" * (w1 + w2 + w3 + w4 + w5 + w6 + w7 + + w8 + w9 + w10 + 3*9))

for op in sorted(summary.keys()):
    val1, val2, val3, val4, val5, val6, val7, val8 = summary[op]
    print(f"{op:<{w1}} | {val1:>{w2},} | {THRESHOLDS[op]:>{w3},} | {val2:>{w4},} | {val3:>{w5},} | {val4:>{w6},} | {val5:>{w7},} | {val6:>{w8},} | {val7:>{w9},} | {val8:>{w10},}")

print()
print()
print("Operation too long command lines")
print("--------------------------------")
print(f"{col1_title:<{w1}} | Query")
print("-" *(w1 + 13 + 3*1))

for op in sorted(OP_TOO_LONG_QUERIES.keys()):
    print(f"{op:<{w1}} | {OP_TOO_LONG_QUERIES[op]:<}")


