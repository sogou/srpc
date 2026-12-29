/*
  Copyright (c) 2020 Sogou, Inc.

  Licensed under the Apache License, Version 2.0 (the "License");
  you may not use this file except in compliance with the License.
  You may obtain a copy of the License at

      http://www.apache.org/licenses/LICENSE-2.0

  Unless required by applicable law or agreed to in writing, software
  distributed under the License is distributed on an "AS IS" BASIS,
  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
  See the License for the specific language governing permissions and
  limitations under the License.
*/

#include <stdio.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <string.h>
#include <string>
#include <gtest/gtest.h>
#include "workflow/WFOperator.h"
#include "workflow/WFFacilities.h"
#include "test_pb.srpc.h"
#include "test_thrift.srpc.h"

using namespace srpc;
using namespace unit;

class ForceShutdown
{
public:
	~ForceShutdown() { google::protobuf::ShutdownProtobufLibrary(); }
} g_holder;

class TestPBServiceImpl : public TestPB::Service
{
public:
	void Add(AddRequest *request, AddResponse *response, RPCContext *ctx) override
	{
		response->set_c(request->a() + request->b());
	}

	void Substr(SubstrRequest *request, SubstrResponse *response, RPCContext *ctx) override
	{
		if (request->has_length())
			response->set_str(std::string(request->str(), request->idx(), request->length()));
		else
			response->set_str(std::string(request->str(), request->idx()));
	}
};

class TestThriftServiceImpl : public TestThrift::Service
{
public:
	int32_t add(const int32_t a, const int32_t b) override
	{
		return a + b;
	}

	void substr(std::string& _return, const std::string& str, const int32_t idx, const int32_t length) override
	{
		if (length < 0)
			_return = std::string(str, idx);
		else
			_return = std::string(str, idx, length);
	}
};

template<class SERVER, class CLIENT>
void test_pb(SERVER& server)
{
	WFFacilities::WaitGroup wg(1);

	RPCClientParams client_params = RPC_CLIENT_PARAMS_DEFAULT;
	TestPBServiceImpl impl;

	server.add_service(&impl);
	EXPECT_TRUE(server.start("127.0.0.1", 9964) == 0) << "server start failed";

	client_params.host = "127.0.0.1";
	client_params.port = 9964;
	CLIENT client(&client_params);

	AddRequest req1;

	req1.set_a(123);
	req1.set_b(456);
	client.Add(&req1, [&client, &wg](AddResponse *response, RPCContext *ctx) {
		EXPECT_EQ(ctx->get_status_code(), RPCStatusOK);
		if (ctx->success())
		{
			EXPECT_EQ(response->c(), 123 + 456);

			SubstrRequest req2;

			req2.set_str("hello world!");
			req2.set_idx(6);
			client.Substr(&req2, [&wg](SubstrResponse *response, RPCContext *ctx) {
				EXPECT_EQ(ctx->get_status_code(), RPCStatusOK);
				EXPECT_TRUE(response->str() == "world!");
				wg.done();
			});
		}
		else
		{
			wg.done();
		}
	});

	wg.wait();

	AddResponse resp1;
	RPCSyncContext ctx1;
	client.Add(&req1, &resp1, &ctx1);
	EXPECT_EQ(ctx1.success, true);
	EXPECT_EQ(resp1.c(), 123 + 456);

	auto fr = client.async_Add(&req1);
	auto res = fr.get();
	EXPECT_EQ(res.second.success, true);
	EXPECT_EQ(res.first.c(), 123 + 456);

	server.stop();
}

template<class SERVER, class CLIENT>
void test_thrift(SERVER& server)
{
	WFFacilities::WaitGroup wg(1);

	RPCClientParams client_params = RPC_CLIENT_PARAMS_DEFAULT;
	TestThriftServiceImpl impl;

	server.add_service(&impl);
	EXPECT_TRUE(server.start("127.0.0.1", 9965) == 0) << "server start failed";

	client_params.host = "127.0.0.1";
	client_params.port = 9965;
	CLIENT client(&client_params);

	TestThrift::addRequest req1;

	req1.a = 123;
	req1.b = 456;
	client.add(&req1, [&client, &wg](TestThrift::addResponse *response, RPCContext *ctx) {
		EXPECT_EQ(ctx->get_status_code(), RPCStatusOK);
		if (ctx->success())
		{
			EXPECT_EQ(response->result, 123 + 456);

			TestThrift::substrRequest req2;

			req2.str = "hello world!";
			req2.idx = 6;
			req2.length = -1;
			client.substr(&req2, [&wg](TestThrift::substrResponse *response, RPCContext *ctx) {
				EXPECT_EQ(ctx->get_status_code(), RPCStatusOK);
				EXPECT_TRUE(response->result == "world!");
				wg.done();
			});
		}
		else
		{
			wg.done();
		}
	});

	wg.wait();

	int32_t c = client.add(123, 456);
	EXPECT_EQ(client.thrift_last_sync_success(), true);
	EXPECT_EQ(c, 123 + 456);

	client.send_add(123, 456);
	c = client.recv_add();
	EXPECT_EQ(client.thrift_last_sync_success(), true);
	EXPECT_EQ(c, 123 + 456);

	server.stop();
}

static bool json_string_read(const std::string& json, size_t piece, std::string& str)
{
	RPCBuffer buf;
	ThriftBuffer buffer(&buf);

	for (size_t i = 0; i < json.size(); i += piece)
	{
		buf.append(json.data() + i, std::min(piece, json.size() - i),
				   BUFFER_MODE_NOCOPY);
	}

	return ThriftJsonUtil::read_string(&buffer, &str);
}

TEST(ThriftJson, string)
{
	const struct
	{
		std::string str;
		std::string json;
	} cases[] = {
		{ "hello", "\"hello\"" },
		{ "a\"b\\c/d\b\f\n\r\te", "\"a\\\"b\\\\c\\/d\\b\\f\\n\\r\\te\"" },
		{ "\x01\x1f", "\"\\u0001\\u001F\"" },
		{ "x\xc3\xa9y", "\"x\\u00E9y\"" },
		{ "\xe4\xbd\xa0\xe5\xa5\xbd", "\"\\u4F60\\u597D\"" },
		{ "\xf0\x9f\x98\x80!", "\"\\uD83D\\uDE00!\"" },
	};
	std::string str;
	std::string json;

	for (const auto& c : cases)
	{
		EXPECT_TRUE(ThriftJsonUtil::escape_string(c.str, json));
		EXPECT_EQ(json, c.json);

		for (size_t piece = 1; piece <= c.json.size(); piece++)
		{
			EXPECT_TRUE(json_string_read(c.json, piece, str)) << c.json;
			EXPECT_EQ(str, c.str);
		}
	}

	// UTF-8 which is not escaped
	EXPECT_TRUE(json_string_read("\"\xe4\xbd\xa0\"", 1, str));
	EXPECT_EQ(str, "\xe4\xbd\xa0");

	// invalid strings
	EXPECT_FALSE(json_string_read("\"\\u12G4\"", 100, str));
	EXPECT_FALSE(json_string_read("\"\\uD83D\"", 100, str));
	EXPECT_FALSE(json_string_read("\"\\uD83Dx\"", 100, str));
	EXPECT_FALSE(json_string_read("\"\\uDE00\"", 100, str));
	EXPECT_FALSE(ThriftJsonUtil::escape_string("\xe4\xbd", json));
	EXPECT_FALSE(ThriftJsonUtil::escape_string("\xc0\x80", json));
	EXPECT_FALSE(ThriftJsonUtil::escape_string("\xed\xa0\x80", json));
	EXPECT_FALSE(ThriftJsonUtil::escape_string("\xff", json));
}

TEST(SRPC, unittest)
{
	RPCServerParams server_params = RPC_SERVER_PARAMS_DEFAULT;
	SRPCServer server(&server_params);

	test_pb<SRPCServer, TestPB::SRPCClient>(server);
	test_thrift<SRPCServer, TestThrift::SRPCClient>(server);
}

TEST(SRPCHttp, unittest)
{
	RPCServerParams server_params = RPC_SERVER_PARAMS_DEFAULT;
	SRPCHttpServer server(&server_params);

	test_pb<SRPCHttpServer, TestPB::SRPCHttpClient>(server);
}

TEST(BRPC, unittest)
{
	RPCServerParams server_params = RPC_SERVER_PARAMS_DEFAULT;
	BRPCServer server(&server_params);

	test_pb<BRPCServer, TestPB::BRPCClient>(server);
}

TEST(Thrift, unittest)
{
	RPCServerParams server_params = RPC_SERVER_PARAMS_DEFAULT;
	ThriftServer server(&server_params);

	test_thrift<ThriftServer, TestThrift::ThriftClient>(server);
}

TEST(ThriftHttp, unittest)
{
	RPCServerParams server_params = RPC_SERVER_PARAMS_DEFAULT;
	ThriftHttpServer server(&server_params);

	test_thrift<ThriftHttpServer, TestThrift::ThriftHttpClient>(server);
}

TEST(SRPC_COMPRESS, unittest)
{
	WFFacilities::WaitGroup wg(1);

	RPCServerParams server_params = RPC_SERVER_PARAMS_DEFAULT;
	RPCClientParams client_params = RPC_CLIENT_PARAMS_DEFAULT;
	SRPCServer server(&server_params);
	TestPBServiceImpl impl;

	server.add_service(&impl);
	EXPECT_TRUE(server.start("127.0.0.1", 9964) == 0) << "server start failed";

	client_params.host = "127.0.0.1";
	client_params.port = 9964;
	TestPB::SRPCClient client(&client_params);

	AddRequest req;

	req.set_a(123);
	req.set_b(456);
	auto&& cb = [](AddResponse *response, RPCContext *ctx) {
		EXPECT_EQ(ctx->get_status_code(), RPCStatusOK);
		EXPECT_EQ(ctx->success(), true);
		EXPECT_EQ(response->c(), 123 + 456);
	};
	auto *t1 = client.create_Add_task(cb);
	auto *t2 = client.create_Add_task(cb);
	auto *t3 = client.create_Add_task(cb);
	auto *t4 = client.create_Add_task(cb);

	t1->set_compress_type(RPCCompressSnappy);
	t2->set_compress_type(RPCCompressGzip);
	t3->set_compress_type(RPCCompressZlib);
	t4->set_compress_type(RPCCompressLz4);
	t1->serialize_input(&req);
	t2->serialize_input(&req);
	t3->serialize_input(&req);
	t4->serialize_input(&req);

	auto& par = *t1 * t2 * t3 * t4;

	par.set_callback([&wg](const ParallelWork *par) {
		wg.done();
	});
	par.start();

	wg.wait();
	server.stop();
}

