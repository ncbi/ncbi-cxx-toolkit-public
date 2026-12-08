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
 * Authors: Dmitri Dmitrienko
 *
 * File Description:
 *
 */
#include <ncbi_pch.hpp>

#include <corelib/ncbithr.hpp>
#include <corelib/ncbidiag.hpp>
#include <corelib/request_ctx.hpp>

#include <objtools/pubseq_gateway/impl/cassandra/blob_storage.hpp>

#include "http_request.hpp"
#include "http_reply.hpp"
#include "http_connection.hpp"
#include "pubseq_gateway.hpp"
#include "pubseq_gateway_exception.hpp"
#include "resolve_processor.hpp"
#include "active_proc_per_request.hpp"

#include "shutdown_data.hpp"
extern SShutdownData    g_ShutdownData;


USING_NCBI_SCOPE;


constexpr string_view   kSeqIdsParam = "seq_ids";
constexpr string_view   kClientIdParam = "client_id";
constexpr string_view   kTimeoutParam = "timeout";
constexpr string_view   kDataSizeParam = "return_data_size";
constexpr string_view   kLogParam = "log";
constexpr string_view   kUsernameParam = "username";
constexpr string_view   kAlertParam = "alert";
constexpr string_view   kResetParam = "reset";
constexpr string_view   kMostRecentTimeParam = "most_recent_time";
constexpr string_view   kMostAncientTimeParam = "most_ancient_time";
constexpr string_view   kHistogramNamesParam = "histogram_names";
const string            kBadUrlMessage = "Unknown request, the provided URL "
                                "is not recognized: ";


int CPubseqGatewayApp::OnBadURL(CHttpRequest &  http_req,
                                shared_ptr<CPSGS_Reply>  reply)
{
    auto                    now = psg_clock_t::now();
    CRequestContextResetter context_resetter;
    CRef<CRequestContext>   context = x_CreateRequestContext(http_req, reply);

    if (context.IsNull()) {
        // The connection was throttled and the request is stopped/closed
        return 0;
    }

    if (x_IsShuttingDown(reply, now)) {
        x_PrintRequestStop(context,
                           CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e503_ServiceUnavailable,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        return 0;
    }

    if (x_IsConnectionAboveSoftLimit(reply, now)) {
        x_PrintRequestStop(context,
                           CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e503_ServiceUnavailable,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        return 0;
    }

    if (http_req.GetPath() == "/") {
        // Special case: no path at all so provide a help message
        try {
            string      fmt;
            string      err_msg;
            if (!x_GetIntrospectionFormat(http_req, fmt, err_msg)) {
                // Basically an incorrect format parameter
                reply->Send400(err_msg.c_str());
                PSG_ERROR(err_msg);
                x_PrintRequestStop(context,
                                   CPSGS_Request::ePSGS_UnknownRequest,
                                   CRequestStatus::e400_BadRequest,
                                   reply->GetBytesSent(),
                                   reply->GetBytesReceived());
                return 0;
            }

            if (fmt == "json") {
                // format is json
                reply->SetContentType(ePSGS_JsonMime);
                reply->SetContentLength(m_HelpMessageJson.size());
                // true => persistent
                reply->SendOk(m_HelpMessageJson.data(),
                              m_HelpMessageJson.size(), true);
                x_PrintRequestStop(context,
                                   CPSGS_Request::ePSGS_UnknownRequest,
                                   CRequestStatus::e200_Ok,
                                   reply->GetBytesSent(),
                                   reply->GetBytesReceived());
                m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_AdminRequest);
            } else {
                // format is html
                reply->SetContentType(ePSGS_HtmlMime);
                reply->SetContentLength(m_HelpMessageHtml.size());
                // true => persistent
                reply->SendOk(m_HelpMessageHtml.data(),
                              m_HelpMessageHtml.size(), true);
                x_PrintRequestStop(context,
                                   CPSGS_Request::ePSGS_UnknownRequest,
                                   CRequestStatus::e200_Ok,
                                   reply->GetBytesSent(),
                                   reply->GetBytesReceived());
                m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_AdminRequest);
            }
        } catch (const exception &  exc) {
            x_Finish500(reply, now, ePSGS_BadURL,
                        "Exception when handling no path URL event: " +
                        string(exc.what()));
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                               CRequestStatus::e500_InternalServerError,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
        } catch (...) {
            x_Finish500(reply, now, ePSGS_BadURL,
                        "Unknown exception when handling no path URL event"sv);
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                               CRequestStatus::e500_InternalServerError,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
        }
    } else {
        try {
            string      bad_url = http_req.GetPath();
            x_SendMessageAndCompletionChunks(reply, now,
                                             kBadUrlMessage +
                                             SanitizeInputValue(NStr::PrintableString(bad_url)),
                                             CRequestStatus::e400_BadRequest,
                                             ePSGS_BadURL,
                                             eDiag_Error);
            auto    bad_url_size = bad_url.size();
            if (bad_url_size > 128) {
                bad_url.resize(128);
                bad_url += "... (truncated; original length: " +
                           to_string(bad_url_size) + ")";
            }

            PSG_WARNING(kBadUrlMessage + bad_url);
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_BadUrlPath);
            m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_NonProtocolRequests);
        } catch (const exception &  exc) {
            x_Finish500(reply, now, ePSGS_BadURL,
                        "Exception when handling a bad URL event: " +
                        string(exc.what()));
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_NonProtocolRequests);
        } catch (...) {
            x_Finish500(reply, now, ePSGS_BadURL,
                        "Unknown exception when handling a bad URL event"sv);
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_NonProtocolRequests);
        }
    }
    return 0;
}


int CPubseqGatewayApp::OnGet(CHttpRequest &  http_req,
                             shared_ptr<CPSGS_Reply>  reply)
{
    auto                    now = psg_clock_t::now();
    CRequestContextResetter context_resetter;
    CRef<CRequestContext>   context = x_CreateRequestContext(http_req, reply);

    if (context.IsNull()) {
        // The connection was throttled and the request is stopped/closed
        return 0;
    }

    if (x_IsShuttingDown(reply, now)) {
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_BlobBySeqIdRequest,
                           CRequestStatus::e503_ServiceUnavailable,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        return 0;
    }
    if (x_IsConnectionAboveSoftLimit(reply, now)) {
        x_PrintRequestStop(context,
                           CPSGS_Request::ePSGS_BlobBySeqIdRequest,
                           CRequestStatus::e503_ServiceUnavailable,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        return 0;
    }

    try {
        SPSGS_RequestBase::EPSGS_Trace  trace = SPSGS_RequestBase::ePSGS_NoTracing;
        int                             hops = 0;
        vector<string>                  enabled_processors;
        vector<string>                  disabled_processors;
        bool                            processor_events = false;

        if (!x_GetCommonIDRequestParams(http_req, reply, now, trace, hops,
                                        enabled_processors, disabled_processors,
                                        processor_events)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_BlobBySeqIdRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        CTempString                             seq_id;
        int                                     seq_id_type;
        SPSGS_RequestBase::EPSGS_CacheAndDbUse  use_cache = SPSGS_RequestBase::ePSGS_CacheAndDb;

        if (!x_ProcessCommonGetAndResolveParams(http_req, reply, now, seq_id,
                                                seq_id_type, use_cache)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_BlobBySeqIdRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        SPSGS_BlobRequestBase::EPSGS_TSEOption  tse_option = SPSGS_BlobRequestBase::ePSGS_OrigTSE;
        if (!x_GetTSEOption(http_req, reply, now, tse_option)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_BlobBySeqIdRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        vector<string>      exclude_blobs = x_GetExcludeBlobs(http_req);

        SPSGS_RequestBase::EPSGS_AccSubstitutioOption
                                subst_option = SPSGS_RequestBase::ePSGS_DefaultAccSubstitution;
        if (!x_GetAccessionSubstitutionOption(http_req, reply, now, subst_option)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_BlobBySeqIdRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        SRequestParameter   client_id_param = x_GetParam(http_req, kClientIdParam);

        double  resend_timeout;
        if (!x_GetResendTimeout(http_req, reply, now, resend_timeout)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_BlobBySeqIdRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        int     send_blob_if_small = 0;
        if (!x_GetSendBlobIfSmallParameter(http_req, reply, now, send_blob_if_small)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_BlobBySeqIdRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        bool    seq_id_resolve = true;  // default
        if (!x_GetSeqIdResolveParameter(http_req, reply, now, seq_id_resolve)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_BlobBySeqIdRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        optional<bool>  include_hup;
        if (!x_GetIncludeHUPParameter(http_req, reply, now, include_hup)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_BlobBySeqIdRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        unique_ptr<SPSGS_RequestBase>
            req(new SPSGS_BlobBySeqIdRequest(
                        string(seq_id.data(), seq_id.size()),
                        seq_id_type, exclude_blobs,
                        tse_option, use_cache, subst_option,
                        resend_timeout,
                        string(client_id_param.m_Value.data(),
                               client_id_param.m_Value.size()),
                        send_blob_if_small, seq_id_resolve,
                        hops, include_hup, trace,
                        processor_events,
                        enabled_processors, disabled_processors,
                        now));
        shared_ptr<CPSGS_Request>
            request = make_shared<CPSGS_Request>(http_req, std::move(req), context);

        bool    have_proc = x_DispatchRequest(context, request, reply);
        if (!have_proc) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_BlobBySeqIdRequest,
                               CRequestStatus::e404_NotFound,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_NoProcessorInstantiated);
        }
    } catch (const exception &  exc) {
        x_Finish500(reply, now, ePSGS_UnknownError,
                    "Exception when handling a get request: " +
                    string(exc.what()));
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_BlobBySeqIdRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    } catch (...) {
        x_Finish500(reply, now, ePSGS_UnknownError,
                    "Unknown exception when handling a get request"sv);
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_BlobBySeqIdRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    }
    return 0;
}


int CPubseqGatewayApp::OnGetBlob(CHttpRequest &  http_req,
                                 shared_ptr<CPSGS_Reply>  reply)
{
    auto                    now = psg_clock_t::now();
    CRequestContextResetter context_resetter;
    CRef<CRequestContext>   context = x_CreateRequestContext(http_req, reply);

    if (context.IsNull()) {
        // The connection was throttled and the request is stopped/closed
        return 0;
    }

    if (x_IsShuttingDown(reply, now)) {
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_BlobBySatSatKeyRequest,
                           CRequestStatus::e503_ServiceUnavailable,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        return 0;
    }

    if (x_IsConnectionAboveSoftLimit(reply, now)) {
        x_PrintRequestStop(context,
                           CPSGS_Request::ePSGS_BlobBySatSatKeyRequest,
                           CRequestStatus::e503_ServiceUnavailable,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        return 0;
    }

    try {
        SPSGS_RequestBase::EPSGS_Trace  trace = SPSGS_RequestBase::ePSGS_NoTracing;
        int                             hops = 0;
        vector<string>                  enabled_processors;
        vector<string>                  disabled_processors;
        bool                            processor_events = false;

        if (!x_GetCommonIDRequestParams(http_req, reply, now, trace, hops,
                                        enabled_processors, disabled_processors,
                                        processor_events)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_BlobBySatSatKeyRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        SPSGS_BlobRequestBase::EPSGS_TSEOption
                            tse_option = SPSGS_BlobRequestBase::ePSGS_OrigTSE;
        if (!x_GetTSEOption(http_req, reply, now, tse_option)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_BlobBySatSatKeyRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        int64_t             last_modified = INT64_MIN;
        if (!x_GetLastModified(http_req, reply, now, last_modified)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_BlobBySatSatKeyRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        SPSGS_RequestBase::EPSGS_CacheAndDbUse  use_cache = SPSGS_RequestBase::ePSGS_CacheAndDb;
        if (!x_GetUseCacheParameter(http_req, reply, now, use_cache)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_BlobBySatSatKeyRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        int     send_blob_if_small = 0;
        if (!x_GetSendBlobIfSmallParameter(http_req, reply, now, send_blob_if_small)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_BlobBySatSatKeyRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        SRequestParameter   client_id_param = x_GetParam(http_req, kClientIdParam);

        SPSGS_BlobId        blob_id;
        if (!x_GetBlobId(http_req, reply, now, blob_id)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_BlobBySatSatKeyRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        optional<bool>      include_hup;
        if (!x_GetIncludeHUPParameter(http_req, reply, now, include_hup)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_BlobBySatSatKeyRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        unique_ptr<SPSGS_RequestBase>
                req(new SPSGS_BlobBySatSatKeyRequest(
                            blob_id, last_modified,
                            tse_option, use_cache,
                            string(client_id_param.m_Value.data(),
                                   client_id_param.m_Value.size()),
                            send_blob_if_small, hops, include_hup, trace,
                            processor_events,
                            enabled_processors, disabled_processors, now));
        shared_ptr<CPSGS_Request>
                request = make_shared<CPSGS_Request>(http_req, std::move(req), context);

        bool    have_proc = x_DispatchRequest(context, request, reply);
        if (!have_proc) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_BlobBySatSatKeyRequest,
                               CRequestStatus::e404_NotFound,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_NoProcessorInstantiated);
        }
    } catch (const exception &  exc) {
        x_Finish500(reply, now, ePSGS_UnknownError,
                    "Exception when handling a getblob request: " +
                    string(exc.what()));
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_BlobBySatSatKeyRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    } catch (...) {
        x_Finish500(reply, now, ePSGS_UnknownError,
                    "Unknown exception when handling a getblob request"sv);
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_BlobBySatSatKeyRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    }
    return 0;
}


int CPubseqGatewayApp::OnResolve(CHttpRequest &  http_req,
                                 shared_ptr<CPSGS_Reply>  reply)
{
    auto                    now = psg_clock_t::now();
    CRequestContextResetter context_resetter;
    CRef<CRequestContext>   context = x_CreateRequestContext(http_req, reply);

    if (context.IsNull()) {
        // The connection was throttled and the request is stopped/closed
        return 0;
    }

    if (x_IsShuttingDown(reply, now)) {
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_ResolveRequest,
                           CRequestStatus::e503_ServiceUnavailable,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        return 0;
    }

    if (x_IsConnectionAboveSoftLimit(reply, now)) {
        x_PrintRequestStop(context,
                           CPSGS_Request::ePSGS_ResolveRequest,
                           CRequestStatus::e503_ServiceUnavailable,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        return 0;
    }

    try {
        SPSGS_RequestBase::EPSGS_Trace  trace = SPSGS_RequestBase::ePSGS_NoTracing;
        int                             hops = 0;
        vector<string>                  enabled_processors;
        vector<string>                  disabled_processors;
        bool                            processor_events = false;

        if (!x_GetCommonIDRequestParams(http_req, reply, now, trace, hops,
                                        enabled_processors, disabled_processors,
                                        processor_events)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_ResolveRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        CTempString                             seq_id;
        int                                     seq_id_type;
        SPSGS_RequestBase::EPSGS_CacheAndDbUse  use_cache = SPSGS_RequestBase::ePSGS_CacheAndDb;

        if (!x_ProcessCommonGetAndResolveParams(http_req, reply, now, seq_id,
                                                seq_id_type, use_cache)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_ResolveRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        SPSGS_ResolveRequest::EPSGS_OutputFormat
                            output_format = SPSGS_ResolveRequest::ePSGS_NativeFormat;
        if (!x_GetOutputFormat(http_req, reply, now, output_format)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_ResolveRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        SPSGS_ResolveRequest::TPSGS_BioseqIncludeData   include_data_flags = 0;
        if (!x_GetResolveFlags(http_req, reply, now, include_data_flags)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_ResolveRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        SPSGS_RequestBase::EPSGS_AccSubstitutioOption
                                subst_option = SPSGS_RequestBase::ePSGS_DefaultAccSubstitution;
        if (!x_GetAccessionSubstitutionOption(http_req, reply, now, subst_option)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_ResolveRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        bool                seq_id_resolve = true;  // default
        if (!x_GetSeqIdResolveParameter(http_req, reply, now, seq_id_resolve)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_ResolveRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        // Parameters processing has finished
        unique_ptr<SPSGS_RequestBase>
            req(new SPSGS_ResolveRequest(
                        string(seq_id.data(), seq_id.size()),
                        seq_id_type, include_data_flags, output_format,
                        use_cache, subst_option, seq_id_resolve, hops, trace,
                        processor_events,
                        enabled_processors, disabled_processors, now));
        shared_ptr<CPSGS_Request>
            request = make_shared<CPSGS_Request>(http_req, std::move(req), context);

        bool    have_proc = x_DispatchRequest(context, request, reply);
        if (!have_proc) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_ResolveRequest,
                               CRequestStatus::e404_NotFound,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_NoProcessorInstantiated);
        }
    } catch (const exception &  exc) {
        x_Finish500(reply, now, ePSGS_UnknownError,
                    "Exception when handling a resolve request: " +
                    string(exc.what()));
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_ResolveRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    } catch (...) {
        x_Finish500(reply, now, ePSGS_UnknownError,
                    "Unknown exception when handling a resolve request"sv);
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_ResolveRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    }
    return 0;
}


int CPubseqGatewayApp::OnGetTSEChunk(CHttpRequest &  http_req,
                                     shared_ptr<CPSGS_Reply>  reply)
{
    auto                    now = psg_clock_t::now();
    CRequestContextResetter context_resetter;
    CRef<CRequestContext>   context = x_CreateRequestContext(http_req, reply);

    if (context.IsNull()) {
        // The connection was throttled and the request is stopped/closed
        return 0;
    }

    if (x_IsShuttingDown(reply, now)) {
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_TSEChunkRequest,
                           CRequestStatus::e503_ServiceUnavailable,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        return 0;
    }

    if (x_IsConnectionAboveSoftLimit(reply, now)) {
        x_PrintRequestStop(context,
                           CPSGS_Request::ePSGS_TSEChunkRequest,
                           CRequestStatus::e503_ServiceUnavailable,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        return 0;
    }

    try {
        SPSGS_RequestBase::EPSGS_Trace  trace = SPSGS_RequestBase::ePSGS_NoTracing;
        int                             hops = 0;
        vector<string>                  enabled_processors;
        vector<string>                  disabled_processors;
        bool                            processor_events = false;

        if (!x_GetCommonIDRequestParams(http_req, reply, now, trace, hops,
                                        enabled_processors, disabled_processors,
                                        processor_events)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_TSEChunkRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        // Mandatory parameter id2_chunk
        int64_t             id2_chunk_value = INT64_MIN;
        if (!x_GetId2Chunk(http_req, reply, now, id2_chunk_value)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_TSEChunkRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        string              id2_info;
        if (!x_GetId2Info(http_req, reply, now, id2_info)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_TSEChunkRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        SPSGS_RequestBase::EPSGS_CacheAndDbUse  use_cache = SPSGS_RequestBase::ePSGS_CacheAndDb;
        if (!x_GetUseCacheParameter(http_req, reply, now, use_cache)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_TSEChunkRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        optional<bool>      include_hup;
        if (!x_GetIncludeHUPParameter(http_req, reply, now, include_hup)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_TSEChunkRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        // All parameters are good
        unique_ptr<SPSGS_RequestBase>
            req(new SPSGS_TSEChunkRequest(
                        id2_chunk_value, id2_info,
                        use_cache, hops, include_hup, trace, processor_events,
                        enabled_processors, disabled_processors, now));
        shared_ptr<CPSGS_Request>
            request = make_shared<CPSGS_Request>(http_req, std::move(req), context);

        bool    have_proc = x_DispatchRequest(context, request, reply);
        if (!have_proc) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_TSEChunkRequest,
                               CRequestStatus::e404_NotFound,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_NoProcessorInstantiated);
        }
    } catch (const exception &  exc) {
        x_Finish500(reply, now, ePSGS_UnknownError,
                    "Exception when handling a get_tse_chunk request: " +
                    string(exc.what()));
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_TSEChunkRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    } catch (...) {
        x_Finish500(reply, now, ePSGS_UnknownError,
                    "Unknown exception when handling a get_tse_chunk request"sv);
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_TSEChunkRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    }
    return 0;
}


int CPubseqGatewayApp::OnGetNA(CHttpRequest &  http_req,
                               shared_ptr<CPSGS_Reply>  reply)
{
    auto                    now = psg_clock_t::now();
    CRequestContextResetter context_resetter;
    CRef<CRequestContext>   context = x_CreateRequestContext(http_req, reply);

    if (context.IsNull()) {
        // The connection was throttled and the request is stopped/closed
        return 0;
    }

    if (x_IsShuttingDown(reply, now)) {
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_AnnotationRequest,
                           CRequestStatus::e503_ServiceUnavailable,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        return 0;
    }

    if (x_IsConnectionAboveSoftLimit(reply, now)) {
        x_PrintRequestStop(context,
                           CPSGS_Request::ePSGS_AnnotationRequest,
                           CRequestStatus::e503_ServiceUnavailable,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        return 0;
    }

    try {
        SPSGS_RequestBase::EPSGS_Trace  trace = SPSGS_RequestBase::ePSGS_NoTracing;
        int                             hops = 0;
        vector<string>                  enabled_processors;
        vector<string>                  disabled_processors;
        bool                            processor_events = false;

        if (!x_GetCommonIDRequestParams(http_req, reply, now, trace, hops,
                                        enabled_processors, disabled_processors,
                                        processor_events)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_AnnotationRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        CTempString                             seq_id;
        int                                     seq_id_type;
        SPSGS_RequestBase::EPSGS_CacheAndDbUse  use_cache = SPSGS_RequestBase::ePSGS_CacheAndDb;

        // true => seq_id is optional
        if (!x_ProcessCommonGetAndResolveParams(http_req, reply, now, seq_id,
                                                seq_id_type, use_cache, true)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_AnnotationRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        SPSGS_ResolveRequest::EPSGS_OutputFormat
                        output_format = SPSGS_ResolveRequest::ePSGS_JsonFormat;
        if (!x_GetOutputFormat(http_req, reply, now, output_format)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_AnnotationRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        // At the moment the only json format is supported (native translates
        // to json). See CXX-10258
        if (output_format != SPSGS_ResolveRequest::ePSGS_JsonFormat &&
            output_format != SPSGS_ResolveRequest::ePSGS_NativeFormat) {
            x_MalformedArguments(
                    reply, now,
                    "Invalid 'fmt' parameter value. The 'get_na' "
                    "request supports 'json' and 'native' values"sv);
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_AnnotationRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }


        // Get the annotation names
        vector<string>          names;
        if (!x_GetNames(http_req, reply, now, names)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_AnnotationRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        // Get other seq ids
        SRequestParameter       seq_ids_param = x_GetParam(http_req, kSeqIdsParam);
        vector<string>          seq_ids;
        if (seq_ids_param.m_Found) {
            if (!seq_ids_param.m_Value.empty()) {
                NStr::Split(seq_ids_param.m_Value, " ", seq_ids);
            }
        }

        if (seq_id.empty() && seq_ids.empty()) {
            x_MalformedArguments(reply, now,
                                 "Neither 'seq_id' nor 'seq_ids' are found in the request"sv);
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_AnnotationRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        // Sanity for seq_id and other seq ids:
        // - remove duplicates from the other seq ids
        // - check that seq_id is not in other seq ids
        if (!seq_ids.empty()) {
            sort(seq_ids.begin(), seq_ids.end());
            auto    last = unique(seq_ids.begin(), seq_ids.end());
            seq_ids.erase(last, seq_ids.end());
        }

        if (!seq_id.empty()) {
            auto    it = find(seq_ids.begin(), seq_ids.end(), seq_id);
            if (it != seq_ids.end()) {
                seq_ids.erase(it);
            }
        }

        SPSGS_BlobRequestBase::EPSGS_TSEOption
                            tse_option = SPSGS_BlobRequestBase::ePSGS_NoneTSE;
        if (!x_GetTSEOption(http_req, reply, now, tse_option)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_AnnotationRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        SRequestParameter   client_id_param = x_GetParam(http_req, kClientIdParam);

        int     send_blob_if_small = 0;
        if (!x_GetSendBlobIfSmallParameter(http_req, reply, now, send_blob_if_small)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_AnnotationRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        double              resend_timeout;
        if (!x_GetResendTimeout(http_req, reply, now, resend_timeout)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_AnnotationRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        bool                seq_id_resolve = true;  // default
        if (!x_GetSeqIdResolveParameter(http_req, reply, now, seq_id_resolve)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_AnnotationRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        optional<CSeq_id::ESNPScaleLimit>    snp_scale_limit;
        if (!x_GetSNPScaleLimit(http_req, reply, now, snp_scale_limit)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_AnnotationRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        optional<bool>      include_hup;
        if (!x_GetIncludeHUPParameter(http_req, reply, now, include_hup)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_AnnotationRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        // Parameters processing has finished
        unique_ptr<SPSGS_RequestBase>
            req(new SPSGS_AnnotRequest(
                        string(seq_id.data(), seq_id.size()),
                        seq_id_type, names, use_cache,
                        resend_timeout,
                        seq_ids,
                        string(client_id_param.m_Value.data(),
                               client_id_param.m_Value.size()),
                        tse_option, send_blob_if_small, seq_id_resolve,
                        snp_scale_limit,
                        hops, include_hup, trace, processor_events,
                        enabled_processors, disabled_processors,
                        now));
        shared_ptr<CPSGS_Request>
            request = make_shared<CPSGS_Request>(http_req, std::move(req), context);

        bool    have_proc = x_DispatchRequest(context, request, reply);
        if (!have_proc) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_AnnotationRequest,
                               CRequestStatus::e404_NotFound,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_NoProcessorInstantiated);
        }
    } catch (const exception &  exc) {
        x_Finish500(reply, now, ePSGS_UnknownError,
                    "Exception when handling a get_na request: " +
                    string(exc.what()));
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_AnnotationRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    } catch (...) {
        x_Finish500(reply, now, ePSGS_UnknownError,
                    "Unknown exception when handling a get_na request"sv);
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_AnnotationRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    }
    return 0;
}


int CPubseqGatewayApp::OnAccessionVersionHistory(CHttpRequest &  http_req,
                                                 shared_ptr<CPSGS_Reply>  reply)
{
    auto                    now = psg_clock_t::now();
    CRequestContextResetter context_resetter;
    CRef<CRequestContext>   context = x_CreateRequestContext(http_req, reply);

    if (context.IsNull()) {
        // The connection was throttled and the request is stopped/closed
        return 0;
    }

    if (x_IsShuttingDown(reply, now)) {
        x_PrintRequestStop(context,
                           CPSGS_Request::ePSGS_AccessionVersionHistoryRequest,
                           CRequestStatus::e503_ServiceUnavailable,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        return 0;
    }

    if (x_IsConnectionAboveSoftLimit(reply, now)) {
        x_PrintRequestStop(context,
                           CPSGS_Request::ePSGS_AccessionVersionHistoryRequest,
                           CRequestStatus::e503_ServiceUnavailable,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        return 0;
    }

    try {
        SPSGS_RequestBase::EPSGS_Trace  trace = SPSGS_RequestBase::ePSGS_NoTracing;
        int                             hops = 0;
        vector<string>                  enabled_processors;
        vector<string>                  disabled_processors;
        bool                            processor_events = false;

        if (!x_GetCommonIDRequestParams(http_req, reply, now, trace, hops,
                                        enabled_processors, disabled_processors,
                                        processor_events)) {
            x_PrintRequestStop(context,
                               CPSGS_Request::ePSGS_AccessionVersionHistoryRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        CTempString                             seq_id;
        int                                     seq_id_type;
        SPSGS_RequestBase::EPSGS_CacheAndDbUse  use_cache = SPSGS_RequestBase::ePSGS_CacheAndDb;

        if (!x_ProcessCommonGetAndResolveParams(http_req, reply, now, seq_id,
                                                seq_id_type, use_cache)) {
            x_PrintRequestStop(context,
                               CPSGS_Request::ePSGS_AccessionVersionHistoryRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        // Parameters processing has finished
        unique_ptr<SPSGS_RequestBase>
            req(new SPSGS_AccessionVersionHistoryRequest(
                        string(seq_id.data(), seq_id.size()),
                        seq_id_type, use_cache, hops, trace, processor_events,
                        enabled_processors, disabled_processors,
                        now));
        shared_ptr<CPSGS_Request>
            request = make_shared<CPSGS_Request>(http_req, std::move(req), context);

        bool    have_proc = x_DispatchRequest(context, request, reply);
        if (!have_proc) {
            x_PrintRequestStop(context,
                               CPSGS_Request::ePSGS_AccessionVersionHistoryRequest,
                               CRequestStatus::e404_NotFound,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_NoProcessorInstantiated);
        }
    } catch (const exception &  exc) {
        x_Finish500(reply, now, ePSGS_UnknownError,
                    "Exception when handling an accession_version_history request: " +
                    string(exc.what()));
        x_PrintRequestStop(context,
                           CPSGS_Request::ePSGS_AccessionVersionHistoryRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    } catch (...) {
        x_Finish500(reply, now, ePSGS_UnknownError,
                    "Unknown exception when handling an accession_version_history request"sv);
        x_PrintRequestStop(context,
                           CPSGS_Request::ePSGS_AccessionVersionHistoryRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    }

    return 0;
}


int CPubseqGatewayApp::OnIPGResolve(CHttpRequest &  http_req,
                                    shared_ptr<CPSGS_Reply>  reply)
{
    auto                    now = psg_clock_t::now();
    CRequestContextResetter context_resetter;
    CRef<CRequestContext>   context = x_CreateRequestContext(http_req, reply);

    if (context.IsNull()) {
        // The connection was throttled and the request is stopped/closed
        return 0;
    }

    if (x_IsShuttingDown(reply, now)) {
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_IPGResolveRequest,
                           CRequestStatus::e503_ServiceUnavailable,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        return 0;
    }

    if (x_IsConnectionAboveSoftLimit(reply, now)) {
        x_PrintRequestStop(context,
                           CPSGS_Request::ePSGS_IPGResolveRequest,
                           CRequestStatus::e503_ServiceUnavailable,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        return 0;
    }

    try {
        vector<string>                  enabled_processors;
        vector<string>                  disabled_processors;
        bool                            processor_events = false;

        if (!x_GetEnabledAndDisabledProcessors(http_req, reply, now, enabled_processors,
                                               disabled_processors)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_IPGResolveRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        processor_events = false;   // default
        if (!x_GetProcessorEventsParameter(http_req, reply, now, processor_events)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_IPGResolveRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        optional<string>        protein;
        if (!x_GetProtein(http_req, reply, now, protein)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_IPGResolveRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        optional<string>        nucleotide;
        if (!x_GetNucleotide(http_req, reply, now, nucleotide)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_IPGResolveRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        int64_t                         ipg = -1;
        if (!x_GetIPG(http_req, reply, now, ipg)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_IPGResolveRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        // Prohibit protein less requests
        if (nucleotide.has_value()) {
            if (!protein.has_value()) {
                x_InsufficientArguments(reply, now,
                                        "If a 'nucleotide' parameter is provided "
                                        "then a 'protein' parameter"
                                        " must be provided as well"sv);
                x_PrintRequestStop(context, CPSGS_Request::ePSGS_IPGResolveRequest,
                                   CRequestStatus::e400_BadRequest,
                                   reply->GetBytesSent(),
                                   reply->GetBytesReceived());
                return 0;
            }
        }

        // Check that at least one of the mandatory parameters are provided
        if (ipg == -1 && !protein.has_value()) {
            x_InsufficientArguments(reply, now,
                                    "At least one of the 'protein' and 'ipg' "
                                    "parameters must be provided"sv);
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_IPGResolveRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        SPSGS_RequestBase::EPSGS_CacheAndDbUse  use_cache = SPSGS_RequestBase::ePSGS_CacheAndDb;
        if (!x_GetUseCacheParameter(http_req, reply, now, use_cache)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_IPGResolveRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        bool    seq_id_resolve = true;  // default
        if (!x_GetSeqIdResolveParameter(http_req, reply, now, seq_id_resolve)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_BlobBySeqIdRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        SPSGS_RequestBase::EPSGS_Trace  trace = SPSGS_RequestBase::ePSGS_NoTracing;
        if (!x_GetTraceParameter(http_req, reply, now, trace)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_IPGResolveRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        // Parameters processing has finished
        unique_ptr<SPSGS_RequestBase>
            req(new SPSGS_IPGResolveRequest(
                        protein,
                        ipg,
                        nucleotide,
                        use_cache,
                        seq_id_resolve,
                        trace, processor_events,
                        enabled_processors, disabled_processors,
                        now));
        shared_ptr<CPSGS_Request>
            request = make_shared<CPSGS_Request>(http_req, std::move(req), context);

        bool    have_proc = x_DispatchRequest(context, request, reply);
        if (!have_proc) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_IPGResolveRequest,
                               CRequestStatus::e404_NotFound,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_NoProcessorInstantiated);
        }
    } catch (const exception &  exc) {
        x_Finish500(reply, now, ePSGS_UnknownError,
                    "Exception when handling an IPG resolve request: " +
                    string(exc.what()));
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_IPGResolveRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    } catch (...) {
        x_Finish500(reply, now, ePSGS_UnknownError,
                    "Unknown exception when handling an IPG resolve request"sv);
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_IPGResolveRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    }

    return 0;
}


string CPubseqGatewayApp::x_PrepareConfigJson(void)
{
    CNcbiOstrstream             conf;
    CNcbiOstrstreamToString     converter(conf);

    GetConfig().Write(conf);

    CJsonNode   conf_info(CJsonNode::NewObjectNode());
    conf_info.SetString("ConfigurationFilePath", GetConfigPath());

    // Need to hide the [ADMIN]/auth_token
    string          conf_file_content = string(converter);
    vector<string>  lines;
    NStr::Split(string(converter), "\n", lines);
    if (!lines.empty()) {
        for (size_t  k = 0; k < lines.size(); ++k) {
            auto    pos = lines[k].find_first_not_of(" \n\r\t");
            string  l_stripped;
            if (pos == string::npos) {
                l_stripped = lines[k];
            } else {
                l_stripped = lines[k].substr(pos);
            }

            if (strncasecmp(l_stripped.c_str(), "auth_token", 10) == 0) {
                lines[k] = "auth_token=*****";
            }
            if (k == 0) {
                conf_file_content = lines[k];
            } else {
                conf_file_content += lines[k];
            }
            if (k != lines.size() - 1) {
                conf_file_content += "\n";
            }
        }
    }

    conf_info.SetString("Configuration", conf_file_content);
    return conf_info.Repr(CJsonNode::fStandardJson);
}


int CPubseqGatewayApp::OnConfig(CHttpRequest &  http_req,
                                shared_ptr<CPSGS_Reply>  reply)
{
    // NOTE: expected to work regardless of the shutdown request

    auto                    now = psg_clock_t::now();
    CRequestContextResetter context_resetter;
    CRef<CRequestContext>   context = x_CreateRequestContext(http_req, reply);

    if (context.IsNull()) {
        // The connection was throttled and the request is stopped/closed
        return 0;
    }

    try {
        if (!x_CheckAuthorization("config", context, http_req, reply, now)) {
            // Did not pass authorization
            return 0;
        }

        reply->SetContentType(ePSGS_JsonMime);
        reply->SetContentLength(m_ConfigReplyJson.size());
        reply->SendOk(m_ConfigReplyJson.data(), m_ConfigReplyJson.size(), false);

        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e200_Ok, reply->GetBytesSent(),
                           reply->GetBytesReceived());
        m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_AdminRequest);
    } catch (const exception &  exc) {
        x_Finish500(reply, now, ePSGS_ConfigError,
                    "Exception when handling a config request: " +
                    string(exc.what()));
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    } catch (...) {
        x_Finish500(reply, now, ePSGS_ConfigError,
                    "Unknown exception when handling a config request"sv);
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    }
    return 0;
}


const string    kConcurrentPrefix = "ConcurrentProcCount_";
const string    kIPThrottlingThresholdPrefix = "ProcessorIPThrottlingThreshold_";
const string    kIPThrottlingLimitPrefix = "ProcessorIPThrottlingLimit_";


void SetValueConditionally(CJsonNode &  node, bool  available,
                           string_view  name, size_t  value)
{
    if (available && value > 0) {
        node.SetInteger(string(name), value);
    } else {
        node.SetString(string(name), "n/a");
    }
}

void SetValueConditionally(CJsonNode &  node, bool  available,
                           string_view  name, double  value)
{
    if (available && value > 0) {
        node.SetDouble(string(name), value);
    } else {
        node.SetString(string(name), "n/a");
    }
}

void SetValueConditionally(CJsonNode &  node, string_view  name, int  value)
{
    if (value >= 0) {
        node.SetInteger(string(name), value);
    } else {
        node.SetString(string(name), "n/a");
    }
}


int CPubseqGatewayApp::OnInfo(CHttpRequest &  http_req,
                              shared_ptr<CPSGS_Reply>  reply)
{
    // NOTE: expected to work regardless of the shutdown request

    auto                    now = psg_clock_t::now();
    CRequestContextResetter context_resetter;
    CRef<CRequestContext>   context = x_CreateRequestContext(http_req, reply);

    if (context.IsNull()) {
        // The connection was throttled and the request is stopped/closed
        return 0;
    }

    try {
        if (!x_CheckAuthorization("info", context, http_req, reply, now)) {
            // Did not pass authorization
            return 0;
        }

        CJsonNode   info(CJsonNode::NewObjectNode());
        auto        app = CPubseqGatewayApp::GetInstance();

        info.SetInteger("PID", CDiagContext::GetPID());
        info.SetString("ExecutablePath", GetProgramExecutablePath());
        info.SetString("CommandLineArguments", x_GetCmdLineArguments());
        info.SetString("StartupDataState",
                       GetCassStartupDataStateMessage(app->GetStartupDataState()));


        double      real_time;
        double      user_time;
        double      system_time;
        bool        process_time_result = CCurrentProcess::GetTimes(&real_time,
                                                                    &user_time,
                                                                    &system_time);
        SetValueConditionally(info, process_time_result,
                              "RealTime"sv, real_time);
        SetValueConditionally(info, process_time_result,
                              "UserTime"sv, user_time);
        SetValueConditionally(info, process_time_result,
                              "SystemTime"sv, system_time);

        Uint8       physical_memory = CSystemInfo::GetTotalPhysicalMemorySize();
        SetValueConditionally(info, true,
                              "PhysicalMemory"sv, physical_memory);

        CProcessBase::SMemoryUsage      mem_usage;
        bool                            mem_used_result = CCurrentProcess::GetMemoryUsage(mem_usage);
        SetValueConditionally(info, mem_used_result,
                              "MemoryUsedTotal"sv, mem_usage.total);
        SetValueConditionally(info, mem_used_result,
                              "MemoryUsedTotalPeak"sv, mem_usage.total_peak);
        SetValueConditionally(info, mem_used_result,
                              "MemoryUsedResident"sv, mem_usage.resident);
        SetValueConditionally(info, mem_used_result,
                              "MemoryUsedResidentPeak"sv, mem_usage.resident_peak);
        SetValueConditionally(info, mem_used_result,
                              "MemoryUsedShared"sv, mem_usage.shared);
        SetValueConditionally(info, mem_used_result,
                              "MemoryUsedData"sv, mem_usage.data);
        SetValueConditionally(info, mem_used_result,
                              "MemoryUsedStack"sv, mem_usage.stack);
        SetValueConditionally(info, mem_used_result,
                              "MemoryUsedText"sv, mem_usage.text);
        SetValueConditionally(info, mem_used_result,
                              "MemoryUsedLib"sv, mem_usage.lib);
        SetValueConditionally(info, mem_used_result,
                              "MemoryUsedSwap"sv, mem_usage.swap);

        int         proc_fd_soft_limit;
        int         proc_fd_hard_limit;
        int         proc_fd_used =
                CCurrentProcess::GetFileDescriptorsCount(&proc_fd_soft_limit,
                                                         &proc_fd_hard_limit);

        SetValueConditionally(info, "ProcFDSoftLimit"sv, proc_fd_soft_limit);
        SetValueConditionally(info, "ProcFDHardLimit"sv, proc_fd_hard_limit);
        SetValueConditionally(info, "ProcFDUsed"sv, proc_fd_used);

        info.SetInteger("CPUCount", CSystemInfo::GetCpuCount());

        int         proc_thread_count = CCurrentProcess::GetThreadCount();
        SetValueConditionally(info, "ProcThreadCount"sv, proc_thread_count);

        info.SetString("Version", PUBSEQ_GATEWAY_VERSION);
        info.SetString("BuildDate", PUBSEQ_GATEWAY_BUILD_DATE);
        info.SetString("StartedAt", m_StartTime.AsString());

        info.SetInteger("ExcludeBlobCacheUserCount",
                        app->GetExcludeBlobCache()->Size());

        map<string, size_t>     concurrent_procs =
                                    m_RequestDispatcher->GetConcurrentCounters();
        for (auto item: concurrent_procs) {
            info.SetInteger(kConcurrentPrefix + item.first,
                            item.second);
        }

        map<string, pair<size_t, size_t>>   ip_throttling_settings =
                                    m_RequestDispatcher->GetIPThrottlingSettings();
        for (auto item: ip_throttling_settings) {
            info.SetInteger(kIPThrottlingThresholdPrefix + item.first,
                            item.second.first);
            info.SetInteger(kIPThrottlingLimitPrefix + item.first,
                            item.second.second);
        }

        PopulatePerRequestMomentousDictionary(info);

        string      content = info.Repr(CJsonNode::fStandardJson);

        reply->SetContentType(ePSGS_JsonMime);
        reply->SetContentLength(content.size());
        reply->SendOk(content.data(), content.size(), false);

        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e200_Ok,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_AdminRequest);
    } catch (const exception &  exc) {
        x_Finish500(reply, now, ePSGS_InfoError,
                    "Exception when handling an info request: " +
                    string(exc.what()));
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    } catch (...) {
        x_Finish500(reply, now, ePSGS_InfoError,
                    "Unknown exception when handling an info request"sv);
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    }
    return 0;
}


int CPubseqGatewayApp::OnStatus(CHttpRequest &  http_req,
                                shared_ptr<CPSGS_Reply>  reply)
{
    // NOTE: expected to work regardless of the shutdown request

    auto                    now = psg_clock_t::now();
    CRequestContextResetter context_resetter;
    CRef<CRequestContext>   context = x_CreateRequestContext(http_req, reply);

    if (context.IsNull()) {
        // The connection was throttled and the request is stopped/closed
        return 0;
    }

    try {
        if (!x_CheckAuthorization("status", context, http_req, reply, now)) {
            // Did not pass authorization
            return 0;
        }

        CJsonNode                       status(CJsonNode::NewObjectNode());

        // Add per datacenter connection information
        uint64_t    total_active_statements = 0;
        if (m_CassSchemaProvider) {
            // multimap is for each connection
            multimap<string, int64_t>   active_stmt = m_CassSchemaProvider->GetActiveStatementsCount();
            // map is per datacenter
            map<string, int64_t>        active_stmt_per_datacenter;

            for (const auto &  item : active_stmt) {
                active_stmt_per_datacenter[item.first] += item.second;
            }

            for (const auto &  item : active_stmt_per_datacenter) {
                string      data_center_id = item.first;
                replace(data_center_id.begin(), data_center_id.end(), ':', '_');
                uint64_t    active_cnt = item.second;

                m_Counters->AppendValueNode(
                    status, "CassandraActiveStatementsCount_" + data_center_id,
                    "Cassandra active statements counter (" + item.first + ")",
                    "Number of currently active statements for the cassandra data center " + item.first,
                    active_cnt);

                total_active_statements += active_cnt;
            }
        }

        m_Counters->AppendValueNode(
            status, CPSGSCounters::ePSGS_CassandraActiveStatements,
            total_active_statements);

        m_Counters->AppendValueNode(
            status, CPSGSCounters::ePSGS_NumberOfConnections,
            static_cast<uint64_t>(m_HttpDaemon->NumOfConnections()));
        m_Counters->AppendValueNode(
            status, CPSGSCounters::ePSGS_SplitInfoCacheSize,
            static_cast<uint64_t>(m_SplitInfoCache->Size()));
        m_Counters->AppendValueNode(
            status, CPSGSCounters::ePSGS_MyNCBIOKCacheSize,
            static_cast<uint64_t>(m_MyNCBIOKCache->Size()));
        m_Counters->AppendValueNode(
            status, CPSGSCounters::ePSGS_MyNCBINotFoundCacheSize,
            static_cast<uint64_t>(m_MyNCBINotFoundCache->Size()));
        m_Counters->AppendValueNode(
            status, CPSGSCounters::ePSGS_MyNCBIErrorCacheSize,
            static_cast<uint64_t>(m_MyNCBIErrorCache->Size()));
        m_Counters->AppendValueNode(
            status, CPSGSCounters::ePSGS_ShutdownRequested,
            g_ShutdownData.m_ShutdownRequested);
        m_Counters->AppendValueNode(
            status, CPSGSCounters::ePSGS_ActiveProcessorGroups,
            static_cast<uint64_t>(GetActiveProcGroupCounter()));

        m_Counters->AppendValueNode(
            status, CPSGSCounters::ePSGS_AsyncLogDroppedMessages,
            static_cast<uint64_t>
                (GetAsyncLogDroppedMessagesCount() -
                 m_AsyncLogDroppedMessagesOffset));
        m_Counters->AppendValueNode(
            status, CPSGSCounters::ePSGS_AsyncLogDroppedRequests,
            static_cast<uint64_t>
                (GetAsyncLogDroppedRequestsCount() -
                 m_AsyncLogDroppedRequestsOffset));

        if (g_ShutdownData.m_ShutdownRequested) {
            auto        now = psg_clock_t::now();
            uint64_t    sec = chrono::duration_cast<chrono::seconds>
                                (g_ShutdownData.m_Expired - now).count();
            m_Counters->AppendValueNode(
                status, CPSGSCounters::ePSGS_GracefulShutdownExpiredInSec, sec);
        } else {
            m_Counters->AppendValueNode(
                status, CPSGSCounters::ePSGS_GracefulShutdownExpiredInSec, "n/a");
        }

        m_Counters->PopulateDictionary(status);

        string      content = status.Repr(CJsonNode::fStandardJson);

        reply->SetContentType(ePSGS_JsonMime);
        reply->SetContentLength(content.size());
        reply->SendOk(content.data(), content.size(), false);

        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e200_Ok, reply->GetBytesSent(),
                           reply->GetBytesReceived());
        m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_AdminRequest);
    } catch (const exception &  exc) {
        x_Finish500(reply, now, ePSGS_StatusError,
                    "Exception when handling a status request: " +
                    string(exc.what()));
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    } catch (...) {
        x_Finish500(reply, now, ePSGS_StatusError,
                    "Unknown exception when handling a status request"sv);
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    }
    return 0;
}


const string    s_Shutdown = "Shutdown request accepted";
const size_t    s_ShutdownSize = s_Shutdown.size();

int CPubseqGatewayApp::OnShutdown(CHttpRequest &  http_req,
                                  shared_ptr<CPSGS_Reply>  reply)
{
    // NOTE: expected to work regardless of the shutdown request

    auto                    now = psg_clock_t::now();
    CRequestContextResetter context_resetter;
    CRef<CRequestContext>   context = x_CreateRequestContext(http_req, reply);

    if (context.IsNull()) {
        // The connection was throttled and the request is stopped/closed
        return 0;
    }

    try {
        if (!x_CheckAuthorization("shutdown", context, http_req, reply, now)) {
            // Did not pass authorization
            return 0;
        }

        string              msg;
        string              username;
        SRequestParameter   username_param = x_GetParam(http_req, kUsernameParam);
        if (username_param.m_Found) {
            username = string(username_param.m_Value.data(),
                              username_param.m_Value.size());
        }

        int                 timeout = 10; // Default: 10 sec
        SRequestParameter   timeout_param = x_GetParam(http_req, kTimeoutParam);
        if (timeout_param.m_Found) {
            try {
                timeout = stoi(string(timeout_param.m_Value.data(),
                                      timeout_param.m_Value.size()));
            } catch (...) {
                msg = "Invalid shutdown request: cannot convert timeout to an integer. ";
                if (username.empty())
                    msg += "Unknown user";
                else
                    msg += "User: " + username;
                PSG_MESSAGE(msg);

                m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_NonProtocolRequests);
                m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_MalformedArgs);
                x_SendMessageAndCompletionChunks(
                        reply, now, "Invalid timeout (must be a positive integer)",
                        CRequestStatus::e400_BadRequest,
                        ePSGS_MalformedParameter, eDiag_Error);
                x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                                   CRequestStatus::e400_BadRequest,
                                   reply->GetBytesSent(),
                                   reply->GetBytesReceived());
                return 0;
            }

            if (timeout < 0) {
                msg = "Invalid shutdown request: timeout must be >= 0. ";
                if (username.empty())
                    msg += "Unknown user";
                else
                    msg += "User: " + username;
                PSG_MESSAGE(msg);

                x_SendMessageAndCompletionChunks(
                        reply, now, "Invalid timeout (must be a positive integer)",
                        CRequestStatus::e400_BadRequest,
                        ePSGS_MalformedParameter, eDiag_Error);
                x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                                   CRequestStatus::e400_BadRequest,
                                   reply->GetBytesSent(),
                                   reply->GetBytesReceived());
                m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_NonProtocolRequests);
                m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_MalformedArgs);
                return 0;
            }
        }

        reply->SetContentType(ePSGS_PlainTextMime);

        msg = "Shutdown request received from ";
        if (username.empty())
            msg += "an unknown user";
        else
            msg += "user " + SanitizeInputValue(username);

        auto        now = psg_clock_t::now();
        auto        expiration = now;
        if (timeout > 0)
           expiration += chrono::seconds(timeout);

        if (g_ShutdownData.m_ShutdownRequested) {
            // Consequent shutdown request
            if (expiration >= g_ShutdownData.m_Expired) {
                msg += ". The previous shutdown expiration is shorter "
                       "than this one. Ignored.";
                PSG_MESSAGE(msg);
                reply->Send409(msg.c_str());
                x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                                   CRequestStatus::e409_Conflict,
                                   reply->GetBytesSent(),
                                   reply->GetBytesReceived());
                return 0;
            }
        }

        // New shutdown request or a shorter expiration request
        PSG_MESSAGE(msg);

        reply->Send202(s_Shutdown.c_str(), s_ShutdownSize);
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e202_Accepted,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());

        // The actual shutdown processing is in s_OnWatchDog() method
        g_ShutdownData.m_Expired = expiration;
        g_ShutdownData.m_ShutdownRequested = true;
    } catch (const exception &  exc) {
        x_Finish500(reply, now, ePSGS_ShutdownError,
                    "Exception when handling a shutdown request: " +
                    string(exc.what()));
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    } catch (...) {
        x_Finish500(reply, now, ePSGS_ShutdownError,
                    "Unknown exception when handling a shutdown request"sv);
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    }
    return 0;
}


int CPubseqGatewayApp::OnGetAlerts(CHttpRequest &  http_req,
                                   shared_ptr<CPSGS_Reply>  reply)
{
    // NOTE: expected to work regardless of the shutdown request

    auto                    now = psg_clock_t::now();
    CRequestContextResetter context_resetter;
    CRef<CRequestContext>   context = x_CreateRequestContext(http_req, reply);

    if (context.IsNull()) {
        // The connection was throttled and the request is stopped/closed
        return 0;
    }

    try {
        if (!x_CheckAuthorization("get_alerts", context, http_req, reply, now)) {
            // Did not pass authorization
            return 0;
        }

        string      content = m_Alerts.Serialize().Repr(CJsonNode::fStandardJson);

        reply->SetContentType(ePSGS_JsonMime);
        reply->SetContentLength(content.size());
        reply->SendOk(content.data(), content.size(), false);

        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e200_Ok, reply->GetBytesSent(),
                           reply->GetBytesReceived());
        m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_AdminRequest);
    } catch (const exception &  exc) {
        x_Finish500(reply, now, ePSGS_GetAlertsError,
                    "Exception when handling a get alerts request: " +
                    string(exc.what()));
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    } catch (...) {
        x_Finish500(reply, now, ePSGS_GetAlertsError,
                    "Unknown exception when handling a get alerts request"sv);
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    }
    return 0;
}


int CPubseqGatewayApp::OnAckAlert(CHttpRequest &  http_req,
                                  shared_ptr<CPSGS_Reply>  reply)
{
    auto                    now = psg_clock_t::now();
    CRequestContextResetter context_resetter;
    CRef<CRequestContext>   context = x_CreateRequestContext(http_req, reply);

    if (context.IsNull()) {
        // The connection was throttled and the request is stopped/closed
        return 0;
    }

    if (x_IsShuttingDown(reply, now)) {
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e503_ServiceUnavailable,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        return 0;
    }

    if (x_IsConnectionAboveSoftLimit(reply, now)) {
        x_PrintRequestStop(context,
                           CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e503_ServiceUnavailable,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        return 0;
    }

    string                  msg;

    try {
        if (!x_CheckAuthorization("ack_alert", context, http_req, reply, now)) {
            // Did not pass authorization
            return 0;
        }

        SRequestParameter   alert_param = x_GetParam(http_req, kAlertParam);
        if (!alert_param.m_Found) {
            x_InsufficientArguments(reply, now, "Missing the 'alert' parameter"sv);
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        SRequestParameter   username_param = x_GetParam(http_req, kUsernameParam);
        if (!username_param.m_Found) {
            x_InsufficientArguments(reply, now, "Missing the 'username' parameter"sv);
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        string  alert(alert_param.m_Value.data(), alert_param.m_Value.size());
        string  username(username_param.m_Value.data(), username_param.m_Value.size());

        switch (m_Alerts.Acknowledge(alert, username)) {
            case ePSGS_AlertNotFound:
                msg = "Alert " + SanitizeInputValue(alert) + " is not found";
                x_SendMessageAndCompletionChunks(
                        reply, now, msg,
                        CRequestStatus::e404_NotFound,
                        ePSGS_MalformedParameter, eDiag_Error);
                PSG_WARNING(msg);
                x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                                   CRequestStatus::e404_NotFound,
                                   reply->GetBytesSent(),
                                   reply->GetBytesReceived());
                m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_AdminRequest);
                break;
            case ePSGS_AlertAlreadyAcknowledged:
                reply->SetContentType(ePSGS_PlainTextMime);
                msg = "Alert " + alert + " has already been acknowledged";
                reply->SendOk(msg.data(), msg.size(), false);
                x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                                   CRequestStatus::e200_Ok,
                                   reply->GetBytesSent(),
                                   reply->GetBytesReceived());
                m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_AdminRequest);
                break;
            case ePSGS_AlertAcknowledged:
                reply->SetContentType(ePSGS_PlainTextMime);
                reply->SendOk(nullptr, 0, true);
                x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                                   CRequestStatus::e200_Ok,
                                   reply->GetBytesSent(),
                                   reply->GetBytesReceived());
                m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_AdminRequest);
                break;
        }
    } catch (const exception &  exc) {
        x_Finish500(reply, now, ePSGS_AckAlertError,
                    "Exception when handling an acknowledge alert request: " +
                    string(exc.what()));
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    } catch (...) {
        x_Finish500(reply, now, ePSGS_AckAlertError,
                    "Unknown exception when handling an acknowledge alert request"sv);
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    }
    return 0;
}


int CPubseqGatewayApp::OnStatistics(CHttpRequest &  http_req,
                                    shared_ptr<CPSGS_Reply>  reply)
{
    auto                    now = psg_clock_t::now();
    CRequestContextResetter context_resetter;
    CRef<CRequestContext>   context = x_CreateRequestContext(http_req, reply);

    if (context.IsNull()) {
        // The connection was throttled and the request is stopped/closed
        return 0;
    }

    if (x_IsShuttingDown(reply, now)) {
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e503_ServiceUnavailable,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        return 0;
    }

    if (x_IsConnectionAboveSoftLimit(reply, now)) {
        x_PrintRequestStop(context,
                           CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e503_ServiceUnavailable,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        return 0;
    }

    try {
        if (!x_CheckAuthorization("statistics", context, http_req, reply, now)) {
            // Did not pass authorization
            return 0;
        }

        // /ADMIN/statistics[?reset=yes(dflt=no)][&most_recent_time=<time>][&most_ancient_time=<time>][histogram_names=name1,name2,...]
        // /ADMIN/statistics[?reset=yes(dflt=no)][&most_recent_time=<time>][&most_ancient_time=<time>]


        bool                    reset = false;
        SRequestParameter       reset_param = x_GetParam(http_req, kResetParam);
        if (reset_param.m_Found) {
            string      err_msg;
            if (!x_IsBoolParamValid(kResetParam, reset_param.m_Value, err_msg)) {
                x_MalformedArguments(reply, now, err_msg);
                x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                                   CRequestStatus::e400_BadRequest,
                                   reply->GetBytesSent(),
                                   reply->GetBytesReceived());
                return 0;
            }
            reset = reset_param.m_Value == "yes"sv;
        }

        if (reset) {
            m_Timing->Reset();
            m_Counters->Reset();

            m_AsyncLogDroppedMessagesOffset = GetAsyncLogDroppedMessagesCount();
            m_AsyncLogDroppedRequestsOffset = GetAsyncLogDroppedRequestsCount();

            reply->SetContentType(ePSGS_PlainTextMime);
            reply->SendOk(nullptr, 0, true);
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                               CRequestStatus::e200_Ok,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_AdminRequest);
            return 0;
        }

        int                 most_recent_time = INT_MIN;
        SRequestParameter   most_recent_time_param = x_GetParam(http_req, kMostRecentTimeParam);
        if (most_recent_time_param.m_Found) {
            string          err_msg;
            try {
                most_recent_time = NStr::StringToInt8(most_recent_time_param.m_Value);
                if (most_recent_time < 0)
                    err_msg = "Invalid " + kMostRecentTimeParam +
                              " value (" + SanitizeInputValue(most_recent_time_param.m_Value) +
                              "). It must be >= 0.";
            } catch (...) {
                err_msg = "Invalid " + kMostRecentTimeParam +
                          " value (" + SanitizeInputValue(most_recent_time_param.m_Value) +
                          "). It must be an integer >= 0.";
            }

            if (!err_msg.empty()) {
                x_MalformedArguments(reply, now, err_msg);
                x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                                   CRequestStatus::e400_BadRequest,
                                   reply->GetBytesSent(),
                                   reply->GetBytesReceived());
                return 0;
            }
        }

        int                 most_ancient_time = INT_MIN;
        SRequestParameter   most_ancient_time_param = x_GetParam(http_req, kMostAncientTimeParam);
        if (most_ancient_time_param.m_Found) {
            string          err_msg;
            try {
                most_ancient_time = NStr::StringToInt8(most_ancient_time_param.m_Value);
                if (most_ancient_time < 0)
                    err_msg = "Invalid most_ancient_time value (" +
                              SanitizeInputValue(most_ancient_time_param.m_Value) +
                              "). It must be >= 0.";
            } catch (...) {
                err_msg = "Invalid most_ancient_time value (" +
                          SanitizeInputValue(most_ancient_time_param.m_Value) +
                          "). It must be an integer >= 0.";
            }

            if (!err_msg.empty()) {
                x_MalformedArguments(reply, now, err_msg);
                x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                                   CRequestStatus::e400_BadRequest,
                                   reply->GetBytesSent(),
                                   reply->GetBytesReceived());
                return 0;
            }
        }

        if (most_ancient_time >= 0 && most_recent_time >= 0) {
            // auto reorder the time if needed
            if (most_recent_time > most_ancient_time) {
                swap(most_recent_time, most_ancient_time);
            }
        }

        vector<CTempString> histogram_names;
        SRequestParameter   histogram_names_param = x_GetParam(http_req, kHistogramNamesParam);
        if (histogram_names_param.m_Found) {
            NStr::Split(histogram_names_param.m_Value, ",", histogram_names);
        }

        vector<pair<int, int>>      time_series;
        if (!x_GetTimeSeries(http_req, reply, now, time_series)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        CJsonNode   timing(m_Timing->Serialize(most_ancient_time,
                                               most_recent_time,
                                               histogram_names,
                                               time_series,
                                               m_Settings.m_TickSpan));
        string      content = timing.Repr(CJsonNode::fStandardJson);

        reply->SetContentType(ePSGS_JsonMime);
        reply->SetContentLength(content.size());
        reply->SendOk(content.data(), content.size(), false);

        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e200_Ok, reply->GetBytesSent(),
                           reply->GetBytesReceived());
        m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_AdminRequest);
    } catch (const exception &  exc) {
        x_Finish500(reply, now, ePSGS_StatisticsError,
                    "Exception when handling a statistics request: " +
                    string(exc.what()));
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    } catch (...) {
        x_Finish500(reply, now, ePSGS_StatisticsError,
                    "Unknown exception when handling a statistics request"sv);
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    }
    return 0;
}


int CPubseqGatewayApp::OnDispatcherStatus(CHttpRequest &  http_req,
                                          shared_ptr<CPSGS_Reply>  reply)
{
    // NOTE: expected to work regardless of the shutdown request

    auto                    now = psg_clock_t::now();
    CRequestContextResetter context_resetter;
    CRef<CRequestContext>   context = x_CreateRequestContext(http_req, reply);

    if (context.IsNull()) {
        // The connection was throttled and the request is stopped/closed
        return 0;
    }

    try {
        CJsonNode  dispatcher_status(CJsonNode::NewArrayNode());

        m_RequestDispatcher->PopulateStatus(dispatcher_status);
        string      content = dispatcher_status.Repr(CJsonNode::fStandardJson);

        reply->SetContentType(ePSGS_JsonMime);
        reply->SetContentLength(content.size());
        reply->SendOk(content.data(), content.size(), false);

        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e200_Ok,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_AdminRequest);
    } catch (const exception &  exc) {
        x_Finish500(reply, now, ePSGS_DispatcherStatusError,
                    "Exception when handling a dispatcher_status request: " +
                    string(exc.what()));
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    } catch (...) {
        x_Finish500(reply, now, ePSGS_DispatcherStatusError,
                    "Unknown exception when handling a dispatcher_status request"sv);
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    }
    return 0;
}


int CPubseqGatewayApp::OnConnectionsStatus(CHttpRequest &  http_req,
                                           shared_ptr<CPSGS_Reply>  reply)
{
    // NOTE: expected to work regardless of the shutdown request

    auto                    now = psg_clock_t::now();
    CRequestContextResetter context_resetter;
    CRef<CRequestContext>   context = x_CreateRequestContext(http_req, reply);

    if (context.IsNull()) {
        // The connection was throttled and the request is stopped/closed
        return 0;
    }

    try {
        string      content;
        char        buf[kPSGToStringBufferSize];

        content.push_back('{');
        content.append("\"hard_limit_conn_refused_cnt\": ")
               .append(buf, PSGToString(m_Counters->GetValue(CPSGSCounters::ePSGS_NumConnHardLimitExceeded), buf));

        content.append(", ")
               .append("\"soft_limit_req_rejected_cnt\": ")
               .append(buf, PSGToString(m_Counters->GetValue(CPSGSCounters::ePSGS_NumReqRefusedDueToSoftLimit), buf));

        content.append(", ")
               .append("\"incoming_connections_cnt\": ")
               .append(buf, PSGToString(m_Counters->GetValue(CPSGSCounters::ePSGS_IncomingConnectionsCounter), buf));

        content.append(", ")
               .append("\"finished_requests_cnt\": ")
               .append(buf, PSGToString(m_Counters->GetFinishedRequestsCounter(), buf));

        content.append(", ")
               .append("\"conn_alert_limit\": ")
               .append(buf, PSGToString(m_Settings.m_TcpMaxConnAlertLimit, buf));

        content.append(", ")
               .append("\"conn_soft_limit\": ")
               .append(buf, PSGToString(m_Settings.m_TcpMaxConnSoftLimit, buf));

        content.append(", ")
               .append("\"conn_hard_limit\": ")
               .append(buf, PSGToString(m_Settings.m_TcpMaxConn, buf));

        content.append(", ")
               .append("\"conn_throttle_threshold\": ")
               .append(buf, PSGToString(m_Settings.m_ConnThrottleThreshold, buf));

        content.append(", ")
               .append("\"conn_throttle_by_host\": ")
               .append(buf, PSGToString(m_Settings.m_ConnThrottleByHost, buf));

        content.append(", ")
               .append("\"conn_throttle_by_site\": ")
               .append(buf, PSGToString(m_Settings.m_ConnThrottleBySite, buf));

        content.append(", ")
               .append("\"conn_throttle_by_process\": ")
               .append(buf, PSGToString(m_Settings.m_ConnThrottleByProcess, buf));

        content.append(", ")
               .append("\"conn_throttle_by_user_agent\": ")
               .append(buf, PSGToString(m_Settings.m_ConnThrottleByUserAgent, buf));

        content.append(", ")
               .append("\"new_throttled_cnt\": ")
               .append(buf, PSGToString(m_Counters->GetValue(CPSGSCounters::ePSGS_NewConnThrottled), buf));

        content.append(", ")
               .append("\"old_throttled_cnt\": ")
               .append(buf, PSGToString(m_Counters->GetValue(CPSGSCounters::ePSGS_OldConnThrottled), buf));

        content.append(", ")
               .append("\"conn_throttle_close_idle_ms\": ")
               .append(buf, PSGToString(lround(m_Settings.m_ConnThrottleCloseIdleSec * 1000), buf));

        content.append(", ")
               .append("\"conn_info\": ")
               .append(m_HttpDaemon->GetConnectionsStatus(reply->GetConnectionId()))
               .push_back('}');

        reply->SetContentType(ePSGS_JsonMime);
        reply->SetContentLength(content.size());
        reply->SendOk(content.data(), content.size(), false);

        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e200_Ok,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_AdminRequest);
    } catch (const exception &  exc) {
        x_Finish500(reply, now, ePSGS_ConnectionsStatusError,
                    "Exception when handling a connections_status request: " +
                    string(exc.what()));
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    } catch (...) {
        x_Finish500(reply, now, ePSGS_ConnectionsStatusError,
                    "Unknown exception when handling a connections_status request"sv);
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    }
    return 0;
}


int CPubseqGatewayApp::OnHello(CHttpRequest &  http_req,
                               shared_ptr<CPSGS_Reply>  reply)
{
    // NOTE: expected to work regardless of the shutdown request

    auto                    now = psg_clock_t::now();
    CRequestContextResetter context_resetter;
    CRef<CRequestContext>   context = x_CreateRequestContext(http_req, reply);

    if (context.IsNull()) {
        // The connection was throttled and the request is stopped/closed
        return 0;
    }

    try {
        string      peer_id;
        if (!x_GetPeerIdParameter(http_req, reply, now, peer_id)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        string      peer_user_agent;
        if (!x_GetPeerUserAgentParameter(http_req, reply, now, peer_user_agent)) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                               CRequestStatus::e400_BadRequest,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            return 0;
        }

        // Parameters are fine; update the connection properties
        reply->UpdatePeerIdAndUserAgent(peer_id, peer_user_agent);
        reply->SetContentType(ePSGS_PlainTextMime);
        reply->SetContentLength(0);
        reply->SendOk("", 0, true);

        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e200_Ok,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_HelloRequest);
    } catch (const exception &  exc) {
        string      err_msg = "Exception when handling a hello request: " + string(exc.what());
        reply->SetContentType(ePSGS_PlainTextMime);
        reply->SetContentLength(err_msg.size());
        reply->Send500(err_msg.c_str());
        PSG_ERROR(err_msg);

        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    } catch (...) {
        string      err_msg = "Unknown exception when handling a hello request";
        reply->SetContentType(ePSGS_PlainTextMime);
        reply->SetContentLength(err_msg.size());
        reply->Send500(err_msg.c_str());
        PSG_ERROR(err_msg);

        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    }
    return 0;
}


int CPubseqGatewayApp::OnTestIO(CHttpRequest &  http_req,
                                shared_ptr<CPSGS_Reply>  reply)
{
    auto                    now = psg_clock_t::now();
    bool                    need_log = false;   // default
    CRequestContextResetter context_resetter;
    CRef<CRequestContext>   context;

    if (x_IsShuttingDown(reply, now)) {
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e503_ServiceUnavailable,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        return 0;
    }

    if (x_IsConnectionAboveSoftLimit(reply, now)) {
        x_PrintRequestStop(context,
                           CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e503_ServiceUnavailable,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        return 0;
    }

    try {
        string                  err_msg;

        SRequestParameter       log_param = x_GetParam(http_req, kLogParam);
        if (log_param.m_Found) {
            if (!x_IsBoolParamValid(kLogParam, log_param.m_Value, err_msg)) {
                x_MalformedArguments(reply, now, err_msg);
                return 0;
            }
            need_log = log_param.m_Value == "yes"sv;
        }

        if (need_log) {
            context = x_CreateRequestContext(http_req, reply);
            if (context.IsNull()) {
                // The connection was throttled and the request is stopped/closed
                return 0;
            }
        }

        // Read the return data size
        SRequestParameter   data_size_param = x_GetParam(http_req, kDataSizeParam);
        long                data_size = 0;
        if (data_size_param.m_Found) {
            data_size = NStr::StringToLong(data_size_param.m_Value);
            if (data_size < 0 || data_size > kMaxTestIOSize) {
                err_msg = "Invalid range of the '" + kDataSizeParam +
                          "' parameter. Accepted values are 0..." +
                          to_string(kMaxTestIOSize);
                x_SendMessageAndCompletionChunks(
                        reply, now, err_msg, CRequestStatus::e400_BadRequest,
                        ePSGS_MalformedParameter, eDiag_Error);
                if (need_log) {
                    PSG_WARNING(err_msg);
                    x_PrintRequestStop(context,
                                       CPSGS_Request::ePSGS_UnknownRequest,
                                       CRequestStatus::e400_BadRequest,
                                       reply->GetBytesSent(),
                                       reply->GetBytesReceived());
                    m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_NonProtocolRequests);
                    m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_MalformedArgs);
                }
                return 0;
            }
        } else {
            err_msg = "The '" + kDataSizeParam + "' must be provided";
            x_SendMessageAndCompletionChunks(
                    reply, now, err_msg, CRequestStatus::e400_BadRequest,
                    ePSGS_InsufficientArguments, eDiag_Error);
            if (need_log) {
                PSG_WARNING(err_msg);
                x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                                   CRequestStatus::e400_BadRequest,
                                   reply->GetBytesSent(),
                                   reply->GetBytesReceived());
                m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_NonProtocolRequests);
                m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_MalformedArgs);
            }
            return 0;
        }

        reply->SetContentType(ePSGS_BinaryMime);
        reply->SetContentLength(data_size);

        // true: persistent
        reply->SendOk(m_IOTestBuffer.get(), data_size, true);

        if (need_log) {
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                               CRequestStatus::e200_Ok,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
            m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_TestIORequest);
        }
    } catch (const exception &  exc) {
        x_Finish500(reply, now, ePSGS_TestIOError,
                    "Exception when handling a test io request: " +
                    string(exc.what()));
        if (need_log)
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                               CRequestStatus::e500_InternalServerError,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
    } catch (...) {
        x_Finish500(reply, now, ePSGS_TestIOError,
                    "Unknown exception when handling a test io request"sv);
        if (need_log)
            x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                               CRequestStatus::e500_InternalServerError,
                               reply->GetBytesSent(),
                               reply->GetBytesReceived());
    }
    return 0;
}


int CPubseqGatewayApp::OnGetSatMapping(CHttpRequest &  http_req,
                                       shared_ptr<CPSGS_Reply>  reply)
{
    auto                    now = psg_clock_t::now();
    CRequestContextResetter context_resetter;
    CRef<CRequestContext>   context = x_CreateRequestContext(http_req, reply);

    if (context.IsNull()) {
        // The connection was throttled and the request is stopped/closed
        return 0;
    }

    if (x_IsShuttingDown(reply, now)) {
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e503_ServiceUnavailable,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        return 0;
    }

    if (x_IsConnectionAboveSoftLimit(reply, now)) {
        x_PrintRequestStop(context,
                           CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e503_ServiceUnavailable,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
        return 0;
    }

    try {
        string      json;
        char        buf[kPSGToStringBufferSize];
        bool        some = false;

        shared_ptr<CSatInfoSchema>  current_schema = m_CassSchemaProvider->GetSchema();
        int32_t                     max_sat = current_schema->GetMaxBlobKeyspaceSat();

        json.push_back('{');
        for (int32_t    sat_n = 0; sat_n <= max_sat; ++sat_n) {
            optional<SSatInfoEntry>     entry = current_schema->GetBlobKeyspace(sat_n);
            if (entry.has_value()) {
                if (some)   json.push_back(',');
                else        some = true;

                json.push_back('"');
                json.append(buf, PSGToString(sat_n, buf))
                    .push_back('"');
                json.push_back(':');
                json.push_back('"');
                json.append(entry->keyspace)
                    .push_back('"');
            }
        }
        json.push_back('}');

        reply->SetContentType(ePSGS_JsonMime);
        reply->SetContentLength(json.size());
        reply->SendOk(json.data(), json.size(), false);

        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e200_Ok, reply->GetBytesSent(),
                           reply->GetBytesReceived());
        m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_SatMappingRequest);
    } catch (const exception &  exc) {
        x_Finish500(reply, now, ePSGS_GetSatMappingError,
                    "Exception when handling a get sat mapping request: " +
                    string(exc.what()));
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    } catch (...) {
        x_Finish500(reply, now, ePSGS_GetSatMappingError,
                    "Unknown exception when handling a get sat mapping request"sv);
        x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                           CRequestStatus::e500_InternalServerError,
                           reply->GetBytesSent(),
                           reply->GetBytesReceived());
    }

    return 0;
}


const string    kShuttingDownMsg = "The server is in process of shutting down";

bool CPubseqGatewayApp::x_IsShuttingDown(shared_ptr<CPSGS_Reply>  reply,
                                         const psg_time_point_t &  create_timestamp)
{
    if (g_ShutdownData.m_ShutdownRequested) {
        x_SendMessageAndCompletionChunks(reply, create_timestamp, kShuttingDownMsg,
                                         CRequestStatus::e503_ServiceUnavailable,
                                         ePSGS_ShuttingDown,
                                         eDiag_Error);
        PSG_WARNING(kShuttingDownMsg);
        return true;
    }
    return false;
}


bool CPubseqGatewayApp::x_IsShuttingDownForZEndPoints(shared_ptr<CPSGS_Reply>  reply,
                                                      bool  verbose)
{
    if (g_ShutdownData.m_ShutdownRequested) {
        if (verbose) {
            CJsonNode   final_json_node = CJsonNode::NewObjectNode();
            final_json_node.SetString("message", kShuttingDownMsg);
            final_json_node.SetByKey("checks", CJsonNode::NewArrayNode());

            string      content = final_json_node.Repr(CJsonNode::fStandardJson);

            reply->SetContentType(ePSGS_JsonMime);
            reply->SetContentLength(content.size());
            x_SendZEndPointReply(CRequestStatus::e503_ServiceUnavailable,
                                 reply, &content);
        } else {
            reply->SetContentType(ePSGS_PlainTextMime);
            reply->SetContentLength(0);
            x_SendZEndPointReply(CRequestStatus::e503_ServiceUnavailable,
                                 reply, nullptr);
        }

        PSG_WARNING(kShuttingDownMsg);
        return true;
    }
    return false;
}


bool CPubseqGatewayApp::x_IsConnectionAboveSoftLimit(shared_ptr<CPSGS_Reply>  reply,
                                                     const psg_time_point_t &  create_timestamp)
{
    if (reply->GetExceedSoftLimitFlag()) {
        // Check the limit against the current number of connections. There is
        // a chance that now the number of connections became less than at the
        // time of establishing the connection

        int64_t     current_below_limit_conn_num = m_HttpDaemon->GetBelowSoftLimitConnCount();
        if (current_below_limit_conn_num <= m_Settings.m_TcpMaxConnSoftLimit) {
            // The number of 'good' connections dropped so can continue as usual.
            // Also, the connection soft limit flag should be reset
            reply->ResetExceedSoftLimitFlag();
            m_HttpDaemon->MigrateConnectionFromAboveLimitToBelowLimit();
            m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_NumConnBadToGoodMigration);
            return false;
        }

        int64_t current_conn_num = m_HttpDaemon->NumOfConnections();
        string  msg = "Too many client connections (currently: " +
                      to_string(current_conn_num) +
                      "; at the time of establishing: " +
                      to_string(reply->GetConnCntAtOpen()) +
                      "), it is over the limit (" +
                      to_string(m_Settings.m_TcpMaxConnSoftLimit) + ")";

        x_SendMessageAndCompletionChunks(reply, create_timestamp, msg,
                                         CRequestStatus::e503_ServiceUnavailable,
                                         ePSGS_ConnectionExceedsSoftLimit,
                                         eDiag_Error);
        m_Alerts.Register(ePSGS_TcpConnSoftLimitExceeded, msg);
        m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_NumReqRefusedDueToSoftLimit);
        reply->IncrementRejectedDueToSoftLimit();
        PSG_ERROR(msg);
        return true;
    }

    return false;
}


bool CPubseqGatewayApp::x_IsConnectionAboveSoftLimitForZEndPoints(shared_ptr<CPSGS_Reply>  reply,
                                                                  bool  verbose)
{
    if (reply->GetExceedSoftLimitFlag()) {
        // Check the limit against the current number of connections. There is
        // a chance that now the number of connections became less than at the
        // time of establishing the connection

        int64_t     current_below_limit_conn_num = m_HttpDaemon->GetBelowSoftLimitConnCount();
        if (current_below_limit_conn_num <= m_Settings.m_TcpMaxConnSoftLimit) {
            // The number of 'good' connections dropped so can continue as usual.
            // Also, the connection soft limit flag should be reset
            reply->ResetExceedSoftLimitFlag();
            m_HttpDaemon->MigrateConnectionFromAboveLimitToBelowLimit();
            m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_NumConnBadToGoodMigration);
            return false;
        }

        int64_t current_conn_num = m_HttpDaemon->NumOfConnections();
        string  msg = "Too many client connections (currently: " +
                      to_string(current_conn_num) +
                      "; at the time of establishing: " +
                      to_string(reply->GetConnCntAtOpen()) +
                      "), it is over the limit (" +
                      to_string(m_Settings.m_TcpMaxConnSoftLimit) + ")";

        if (verbose) {
            CJsonNode   final_json_node = CJsonNode::NewObjectNode();
            final_json_node.SetString("message", msg);
            final_json_node.SetByKey("checks", CJsonNode::NewArrayNode());

            string      content = final_json_node.Repr(CJsonNode::fStandardJson);

            reply->SetContentType(ePSGS_JsonMime);
            reply->SetContentLength(content.size());
            x_SendZEndPointReply(CRequestStatus::e503_ServiceUnavailable,
                                 reply, &content);
        } else {
            reply->SetContentType(ePSGS_PlainTextMime);
            reply->SetContentLength(0);
            x_SendZEndPointReply(CRequestStatus::e503_ServiceUnavailable,
                                 reply, nullptr);
        }

        m_Alerts.Register(ePSGS_TcpConnSoftLimitExceeded, msg);
        m_Counters->Increment(nullptr, CPSGSCounters::ePSGS_NumReqRefusedDueToSoftLimit);
        reply->IncrementRejectedDueToSoftLimit();
        PSG_ERROR(msg);
        return true;
    }
    return false;
}


// true => some processors were instantiated
// false => no suitable processor
bool CPubseqGatewayApp::x_DispatchRequest(CRef<CRequestContext> &  context,
                                          shared_ptr<CPSGS_Request>  request,
                                          shared_ptr<CPSGS_Reply>  reply)
{
    list<string>    processor_names =
            m_RequestDispatcher->PreliminaryDispatchRequest(request, reply);
    if (processor_names.empty())
        return false;

    CDiagContext::SetRequestContext(context);
    GetDiagContext().Extra().Print("psg_request_id", request->GetRequestId());

    reply->SetRequestId(request->GetRequestId());

    auto    http_conn = reply->GetHttpReply()->GetHttpConnection();

    CHttpConnection::EPSGS_PostponeResultType   postpone_result =
            http_conn->Postpone(request, reply,
                                std::move(processor_names));

    if (postpone_result == CHttpConnection::ePSGS_Backlog) {
        // Backlog event => maybe need to log data
        if (m_Settings.m_BacklogDataEnable) {
            // Collection is switched on. The 'now' time is very close to the
            // request saved time. So use it to check that saving of the info
            // does not happened too often
            size_t      last_data_ago_ms = chrono::duration_cast<chrono::milliseconds>(
                                            request->GetStartTimestamp() - m_LastBacklogDataSaving.load()).count();
            if (last_data_ago_ms > m_Settings.m_BacklogDataMinDelayMs) {
                // Last saving of the backlog data was longer ago than the
                // setting. So let's collect the data

                m_LastBacklogDataSaving = request->GetStartTimestamp();

                // The data consists of two parts:
                // - this particular connection where the event has happened. A
                //   detailed information should be collected
                // - other connections. Only brief information is collected.
                string  json;

                json.append("{\"self_conn\": ")
                    .append(http_conn->GetInternalState())
                    .append(", \"other_conns\": ")
                    .append(m_HttpDaemon->GetConnectionsInfoOnBacklog());
                json.push_back('}');

                GetDiagContext().Extra().Print("state_on_backlog_event", json);
            }
        }
    }
    return true;
}



bool CPubseqGatewayApp::x_CheckAuthorization(const string &  request_name,
                                             CRef<CRequestContext>   context,
                                             CHttpRequest &  http_req,
                                             shared_ptr<CPSGS_Reply>  reply,
                                             const psg_time_point_t &  now)
{
    if (m_Settings.m_AuthToken.empty()) {
        // Authorization has not been configured. So all good, nothing to do.
        return true;
    }

    if (!m_Settings.IsAuthProtectedCommand(request_name)) {
        // This command is not protected by the auth token
        return true;
    }


    optional<string>    auth_token = http_req.GetAdminAuthToken();
    bool                auth_good = false;
    if (auth_token.has_value()) {
        auth_good = m_Settings.m_AuthToken == auth_token.value();
    }

    if (auth_good) {
        // Token found and it matches what is in the configuration
        return true;
    }

    // Here: authorization token is not found or does not match
    string              username;
    SRequestParameter   username_param = x_GetParam(http_req, kUsernameParam);
    if (username_param.m_Found) {
        username = string(username_param.m_Value.data(),
                          username_param.m_Value.size());
    }

    string  msg = "Unauthorized " + request_name + " request: ";
    if (auth_token.has_value()) {
        msg += "invalid authorization token. ";
    } else {
        msg += "authorization token not found. ";
    }

    if (username.empty()) {
        msg += "Unknown user";
    } else {
        msg += "User: " + username;
    }

    PSG_MESSAGE(msg);

    // The user always receives a fixed message regardless of the reason.
    // This is an additional security measure.
    x_SendMessageAndCompletionChunks(
                        reply, now, "Request is not authorized",
                        CRequestStatus::e401_Unauthorized,
                        ePSGS_Unauthorised, eDiag_Error);
    x_PrintRequestStop(context, CPSGS_Request::ePSGS_UnknownRequest,
                       CRequestStatus::e401_Unauthorized,
                       reply->GetBytesSent(),
                       reply->GetBytesReceived());
    return false;
}

