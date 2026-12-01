# $Id$

PROJ_TAG = test

APP = test_wgs_loader_mt
SRC = test_wgs_loader_mt ../../bam/test/vdb_user_agent

REQUIRES = Boost.Test.Included Boost.Thread MT

CPPFLAGS = $(ORIG_CPPFLAGS) $(SRA_INCLUDE) $(BOOST_INCLUDE)

LIB = ncbi_xloader_wgs $(SRAREAD_LIBS) xobjreadex $(OBJREAD_LIBS) xobjutil \
      test_boost $(OBJMGR_LIBS)

LIBS = $(GENBANK_THIRD_PARTY_LIBS) $(BOOST_LIBPATH) $(BOOST_THREAD_LIBS) $(SRA_SDK_SYSLIBS) $(CMPRS_LIBS) $(NETWORK_LIBS) $(ORIG_LIBS)

POST_LINK = $(VDB_POST_LINK)

CHECK_COPY     = test_wgs_loader_mt.ini test_wgs_loader_mt.sh
CHECK_CMD      = test_wgs_loader_mt.sh
CHECK_TIMEOUT  = 300

WATCHERS = vasilche ucko
