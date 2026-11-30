#ifndef ALGO_GNOMON___COMPACT_SAM_HPP
#define ALGO_GNOMON___COMPACT_SAM_HPP

/*  $Id$
 * ===========================================================================
 *
 *                            PUBLIC DOMAIN NOTICE
 *               National Center for Biotechnology Information
 *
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
 * Authors:  Eyal Mozes
 *
 * File Description:
 *
 */

#include <algo/align/util/blast_tabular.hpp>

BEGIN_SCOPE(ncbi)

class NCBI_XALGOGNOMON_EXPORT CCompactSAM
{
public:
    typedef vector<string> TSamFields;

    void AddAlignment(const string &contig, int strand,
                      int mate, TSamFields &fields);

    void RunCompaction();

    void WriteSAM(CNcbiOstream &os);

    static void SetParams(double a_min_output_idty,
                          double a_min_output_cov,
                          double a_penalty,
                          int    a_min_query_len,
                          int    a_max_intron,
                          string a_run_id);

    void Clear() { m_compact_aligns.clear(); }

private:
    typedef CBlastTabular          THit;
    typedef CRef<THit>             THitRef;
    typedef vector<THitRef>        THitRefs;
    template<typename T>
    using TMatrix = array<array<T, 2>, 2>;

    struct Exon {
        int m_qfrom = 0;
        int m_qto = 0;
        int m_sfrom = 0;
        int m_sto = 0;
        int m_matches = 0;
        int m_mismatches = 0;
        int m_indels = 0;
        int m_align_len = 0;
        int m_score = 0;
    };

    struct AlignInfo {
        pair<int, int> m_range;
        int            m_score = 0;
        bool           m_above_thresholds = false;
        TSamFields     m_fields;
        AlignInfo*     m_matep = nullptr;  // if other mate was found
        vector<Exon>   m_exons;
    };
    typedef list<AlignInfo> TAlignInfoList;

    void FindCompactAligns();
    void ConnectPairs();
    void SelectBestLocations();
    bool CompatiblePair(const AlignInfo& left, const AlignInfo& right);
    void FormatResults();

    Exon GetNextExon(string& cigar_string, string& MD_tag, int qfrom, int sfrom);
    int ProcessSAM(const vector<string>& tags, vector<Exon>& exons);
    void FormatPaired(AlignInfo& ai, int mate, int strand, int count, int index, bool left);
    void FormatSingle(AlignInfo& ai, int mate, int strand, int count, int index);

    static double      m_min_output_idty;
    static double      m_min_output_cov;
    static double      m_penalty;
    static double      m_min_singleton_idty;
    static int         m_min_singleton_idty_bps;
    static int         m_min_query_len;
    static int         m_max_intron;
    // When set (via -run-id), stamped as ZR:Z:<run> on every emitted record.
    static string      g_run_id;


    map<string, TMatrix<TAlignInfoList>> m_compact_aligns;  // [contig][mate][strand] list of AlignInfo
};

END_SCOPE(ncbi)


#endif  // ALGO_GNOMON___COMPACT_SAM_HPP
