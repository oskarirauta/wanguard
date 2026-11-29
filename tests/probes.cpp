#include "probes.hpp"
#include "dns_wire.hpp"
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <vector>

static std::vector<uint8_t> response_for(const std::vector<uint8_t>& query,uint16_t flags,uint16_t answers) {
	std::vector<uint8_t> response(query.begin(),query.begin()+12);
	response[2]=(uint8_t)(flags>>8); response[3]=(uint8_t)flags;
	response[6]=(uint8_t)(answers>>8); response[7]=(uint8_t)answers;
	response.insert(response.end(),query.begin()+12,query.end());
	if(answers) response.insert(response.end(),{0xc0,0x0c, 0,1, 0,1, 0,0,0,60, 0,4, 1,2,3,4});
	return response;
}

int main() {
	auto bad_address=icmp_probe("not-an-ip","lo",1);
	assert(!bad_address.available && !bad_address.success && bad_address.error_code==EINVAL);

	const auto localhost=icmp_probe("127.0.0.1","lo",1);
	if(!localhost.available && (localhost.error_code==EPERM || localhost.error_code==EACCES))
		std::puts("Skipping localhost ICMP: socket permissions unavailable");
	else
		assert(localhost.available && localhost.success);

	auto bad_server=dns_probe("example.com","not-an-ip","lo",1);
	assert(!bad_server.available && !bad_server.success && bad_server.error_code==EINVAL);

	auto bad_name=dns_probe("bad..name","127.0.0.1","",1);
	assert(!bad_name.available && !bad_name.success && bad_name.error_code==EINVAL);

	std::vector<uint8_t> query;
	assert(dns_wire::build_a_query("example.com.",0x1234,query));
	assert(query.size()==29 && query[0]==0x12 && query[1]==0x34);
	assert(query[2]==1 && query[5]==1 && query[query.size()-4]==0 && query.back()==1);
	assert(!dns_wire::build_a_query("bad..name",1,query));
	assert(!dns_wire::build_a_query("-bad.example",1,query));
	assert(!dns_wire::build_a_query(std::string(64,'a')+".example",1,query));
	assert(dns_wire::build_a_query("example.com",0x1234,query));

	auto good=response_for(query,0x8180,1);
	auto parsed=dns_wire::parse_response(good.data(),good.size(),query);
	assert(parsed.valid && parsed.success && parsed.answers==1 && parsed.rcode==0);
	auto nx=response_for(query,0x8183,0);
	parsed=dns_wire::parse_response(nx.data(),nx.size(),query);
	assert(parsed.valid && !parsed.success && parsed.rcode==3);
	auto other_query=query;
	other_query[1]^=1;
	parsed=dns_wire::parse_response(good.data(),good.size(),other_query);
	assert(!parsed.valid);
	auto wrong_question=good;
	wrong_question[13]='z';
	assert(!dns_wire::parse_response(wrong_question.data(),wrong_question.size(),query).valid);
	wrong_question=good;
	wrong_question[query.size()-1]=2;
	assert(!dns_wire::parse_response(wrong_question.data(),wrong_question.size(),query).valid);
	auto unrelated=good;
	unrelated[query.size()+1]=20; // owner is "com", rather than "example.com"
	parsed=dns_wire::parse_response(unrelated.data(),unrelated.size(),query);
	assert(parsed.valid && !parsed.success);
	auto alias=response_for(query,0x8180,0);
	alias[7]=1;
	alias.insert(alias.end(),{0xc0,12,0,5,0,1,0,0,0,60,0,2,0xc0,20});
	parsed=dns_wire::parse_response(alias.data(),alias.size(),query);
	assert(parsed.valid && !parsed.success);
	alias[7]=2;
	alias.insert(alias.end(),{0xc0,20,0,1,0,1,0,0,0,60,0,4,1,2,3,4});
	assert(dns_wire::parse_response(alias.data(),alias.size(),query).success);
	auto loop=alias;
	const auto pointer=query.size()+12;
	loop[pointer+1]=static_cast<uint8_t>(pointer);
	assert(!dns_wire::parse_response(loop.data(),loop.size(),query).valid);
	good.pop_back();
	parsed=dns_wire::parse_response(good.data(),good.size(),query);
	assert(!parsed.valid);
	auto tc=response_for(query,0x8380,1);
	parsed=dns_wire::parse_response(tc.data(),tc.size(),query);
	assert(parsed.valid && parsed.truncated && !parsed.success);
}
