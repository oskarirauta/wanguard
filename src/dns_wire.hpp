#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace dns_wire {

struct Response {
	bool valid = false;
	bool success = false;
	bool truncated = false;
	uint16_t rcode = 0;
	uint16_t answers = 0;
};

inline bool append_name(const std::string& name,std::vector<uint8_t>& out) {
	if(name.empty() || name.size()>254 || name.front()=='.') return false;
	const auto initial_size=out.size();
	size_t start=0;
	while(start<name.size()) {
		size_t end=name.find('.',start);
		if(end==std::string::npos) end=name.size();
		if(end==start) return false;
		size_t length=end-start;
		if(length>63 || name[start]=='-' || name[end-1]=='-') return false;
		for(size_t i=start;i<end;++i)
			if(!((name[i]>='a'&&name[i]<='z')||(name[i]>='A'&&name[i]<='Z')||
			     (name[i]>='0'&&name[i]<='9')||name[i]=='-')) return false;
		out.push_back((uint8_t)length);
		out.insert(out.end(),name.begin()+start,name.begin()+end);
		start=end+1;
	}
	out.push_back(0);
	return out.size()-initial_size<=255;
}

inline bool build_a_query(const std::string& name,uint16_t id,std::vector<uint8_t>& out) {
	out.clear();
	out={ (uint8_t)(id>>8),(uint8_t)id, 0x01,0x00, 0x00,0x01, 0x00,0x00, 0x00,0x00, 0x00,0x00 };
	if(!append_name(name,out)) { out.clear(); return false; }
	out.insert(out.end(),{0x00,0x01,0x00,0x01}); // QTYPE=A, QCLASS=IN
	return true;
}

inline uint16_t read_u16(const uint8_t* data) {
	return (uint16_t(data[0])<<8)|data[1];
}

// Store normalized wire labels so label boundaries remain unambiguous.
inline bool read_name(const uint8_t* data, size_t size, size_t& offset, std::string& name) {
	name.clear();
	size_t cursor=offset;
	size_t pointer_limit=size;
	bool jumped=false;
	while(cursor<size) {
		const uint8_t length=data[cursor++];
		if((length&0xc0)==0xc0) {
			if(cursor>=size) return false;
			const size_t target=((length&0x3f)<<8)|data[cursor++];
			const size_t pointer=cursor-2;
			if(target<12 || target>=pointer || pointer>=pointer_limit) return false;
			if(!jumped) offset=cursor;
			jumped=true;
			pointer_limit=pointer;
			cursor=target;
			continue;
		}
		if(length>63 || cursor+length>size || name.size()+1+length>255) return false;
		name.push_back(static_cast<char>(length));
		for(size_t i=0;i<length;++i) {
			const auto c=data[cursor++];
			name.push_back(static_cast<char>(c>='A' && c<='Z'?c+('a'-'A'):c));
		}
		if(length==0) {
			if(!jumped) offset=cursor;
			return true;
		}
	}
	return false;
}

inline Response parse_response(const uint8_t* data, size_t size,
		const std::vector<uint8_t>& query) {
	if(!data || size<12 || query.size()<17 || read_u16(data)!=read_u16(query.data()))
		return {};
	const uint16_t flags=read_u16(data+2);
	if((flags&0xf800)!=0x8000 || read_u16(data+4)!=1) return {};

	size_t offset=12, query_offset=12;
	std::string requested, question;
	if(!read_name(query.data(),query.size(),query_offset,requested) ||
	   !read_name(data,size,offset,question) || question!=requested ||
	   offset+4>size || read_u16(data+offset)!=1 || read_u16(data+offset+2)!=1)
		return {};
	offset+=4;

	Response out;
	out.valid=true;
	out.truncated=(flags&0x0200)!=0;
	out.rcode=flags&0x000f;
	out.answers=read_u16(data+6);
	if(out.truncated) return out;

	std::set<std::string> addresses;
	std::map<std::string,std::string> aliases;
	const unsigned records=unsigned(out.answers)+read_u16(data+8)+read_u16(data+10);
	for(unsigned i=0;i<records;++i) {
		std::string owner;
		if(!read_name(data,size,offset,owner) || offset+10>size) return {};
		const auto type=read_u16(data+offset);
		const auto klass=read_u16(data+offset+2);
		const auto length=read_u16(data+offset+8);
		offset+=10;
		const auto end=offset+length;
		if(end>size) return {};
		if(i<out.answers && klass==1) {
			if(type==1 && length==4) addresses.insert(owner);
			if(type==5) {
				std::string target;
				if(!read_name(data,size,offset,target) || offset!=end) return {};
				const auto [entry,inserted]=aliases.emplace(owner,target);
				if(!inserted && entry->second!=target) return {};
			}
		}
		offset=end;
	}
	if(out.rcode!=0) return out;
	for(size_t hops=0;hops<=aliases.size();++hops) {
		auto alias=aliases.find(requested);
		if(alias==aliases.end()) {
			out.success=addresses.contains(requested);
			break;
		}
		requested=alias->second;
	}
	return out;
}

}
