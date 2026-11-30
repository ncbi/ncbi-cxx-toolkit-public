/*  $Id$
 * ===========================================================================
 *
 *                            PUBLIC DOMAIN NOTICE
 *               National Center for Biotechnology Information *
 *  This software/database is a "United States Government Work" under the
 *  terms of the United States Copyright Act.  It was written as part of
 *  the author's official duties as a United States Government employee and
 *  thus cannot be copyrighted.  This software/database is freely available
 *  to the public for use. The National Library of Medicine and the U.S.
 *  Government have not placed any restriction on its use or reproduction.
 *
 *  Although all reasonable efforts have been taken to ensure the accuracy
 *  and reliability of the software and data, the NLM and the U.S.
 *  Government do not and cannot warrant the performance or results that
 *  may be obtained by using this software or data. The NLM and the U.S.
 *  Government disclaim all warranties, express or implied, including
 *  warranties of performance, merchantability or fitness for any particular
 *  purpose.
 *
 *  Please cite the author in any work or product based on this material.
 *
 * ===========================================================================
 *
 * Authors:  Alexandre Souvorov
 *
 * File Description:
 * Test application for selecting compact SAM alignments
 *
 */

#include <ncbi_pch.hpp>
#include <corelib/ncbiapp.hpp>
#include <corelib/ncbienv.hpp>
#include <corelib/ncbiargs.hpp>

#include <algo/gnomon/compact_sam.hpp>

USING_NCBI_SCOPE;
    
class CCompactSAMApplication : public CNcbiApplication
{
public:
    virtual void Init();
    virtual int  Run();
};

void CCompactSAMApplication::Init()
{
    SetDiagPostLevel(eDiag_Info);

    unique_ptr<CArgDescriptions> argdescr(new CArgDescriptions);
    argdescr->SetUsageContext(GetArguments().GetProgramBasename(),
                              "compact_sam expects SAM alignments at stdin collated by query, e.g. with 'sort -k 1,1'");

    argdescr->AddDefaultKey("min_output_identity", "min_output_identity", "Minimal identity for output alignments",
                            CArgDescriptions::eDouble, "0.9");

    argdescr->AddDefaultKey("min_output_coverage", "min_output_coverage", "Minimal coverage for output alignments",
                            CArgDescriptions::eDouble, "0.9");

    argdescr->AddDefaultKey("penalty", "penalty", "Per-compartment penalty",
                            CArgDescriptions::eDouble, "0.55");
    
    argdescr->AddDefaultKey ("max_intron", "max_intron", 
                             "Maximum intron length (in base pairs)",
                             CArgDescriptions::eInteger,
                             "1200000");

    argdescr->AddDefaultKey("min_query_len", "min_query_len", 
                            "Minimum length for individual cDNA sequences.",
                            CArgDescriptions::eInteger, "50");

    argdescr->AddFlag("nocheck","Don't check if reads are collated (saves memory)");

    argdescr->AddOptionalKey("run-id", "run_id",
                             "Stamp each output record with ZR:Z:<run_id> so a merged BAM can be attributed per run downstream",
                             CArgDescriptions::eString);

    CArgAllow* constrain01 (new CArgAllow_Doubles(0.0, 1.0));
    argdescr->SetConstraint("penalty", constrain01);
    argdescr->SetConstraint("min_output_identity", constrain01);
    argdescr->SetConstraint("min_output_coverage", constrain01);

    CArgAllow_Integers* constrain_minqlen (new CArgAllow_Integers(21,99999));
    argdescr->SetConstraint("min_query_len", constrain_minqlen);

    SetupArgDescriptions(argdescr.release());
}

int CCompactSAMApplication::Run(void)
{
    const CArgs& args(GetArgs());
    CCompactSAM::SetParams(args["min_output_identity"].AsDouble(),
                           args["min_output_coverage"].AsDouble(),
                           args["penalty"].AsDouble(),
                           args["min_query_len"].AsInteger(),
                           args["max_intron"].AsInteger(),
                           args["run-id"] ? args["run-id"].AsString()
                                          : kEmptyStr);
    bool check = !args["nocheck"];

    string line;
    string read_old;
    set<string> previous_reads;
    CCompactSAM compactor;
    while(getline(cin, line)) {
        if(line.empty())
            continue;
        if(line[0] == '@') {
            cout << line << endl;
            continue;
        }
        vector<string> fields;
        NStr::Split(line, "\t", fields, 0);
        string read = fields[0];
        if(read != read_old) {                                             // select and emit alignments for read; clear storage
            if(check && !previous_reads.insert(read_old).second) {
                cerr << "Input collated by reads is expected" << endl;
                exit(1);                                
            }
            compactor.RunCompaction();
            compactor.WriteSAM(cout);
            compactor.Clear();
        }
        read_old = read;

        // separate contigs/mates/strands
        string contig = fields[2];
        int flag = std::stoi(fields[1]);
        int strand = (flag&16) ? 1 : 0;
        int mate = (flag&128) ? 1 : 0;
        compactor.AddAlignment(contig, strand, mate, fields);
    }
    
    // deal with the last read
    if(check && !previous_reads.insert(read_old).second) {
        cerr << "Input collated by reads is expected" << endl;
        exit(1);                                
    }
    compactor.RunCompaction();
    compactor.WriteSAM(cout);

    return 0;
}

int main(int argc, const char* argv[])
{
    // Execute main application function
    return CCompactSAMApplication().AppMain(argc, argv, 0, eDS_ToStderr);
}
