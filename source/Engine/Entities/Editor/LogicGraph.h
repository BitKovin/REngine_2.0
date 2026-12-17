#pragma once

// logic_graph: runs a script the node editor generated (<name>.g.rscript). Level keyvalues:
//   graph         path of the node editor's graph file (".rgraph.json") inside the game data; the script it compiles to sits beside it (".g.rscript")
//   script        (older levels) path of the compiled script itself
//   var_<symbol>  value of an exposed graph variable, set before OnScriptInitialized / OnStart run
// Does nothing when the engine is built without rscript.

#include "../../Entity.h"
#include "../../Scripting/ScriptHost.h"


#include <rscript.h>
#include "../../FileSystem/FileSystem.h"


class LogicGraph : public Entity
{
public:

	std::string scriptPath = "";
	std::map<std::string, std::string> variables;

	// <dir>/<name>.rgraph.json -> <dir>/<name>.g.rscript (the node editor writes the compiled script beside the graph)
	static std::string CompiledScriptOf(const std::string& graphPath)
	{
		const std::string suffix = ".rgraph.json";
		if (graphPath.size() > suffix.size() && graphPath.compare(graphPath.size() - suffix.size(), suffix.size(), suffix) == 0)
			return graphPath.substr(0, graphPath.size() - suffix.size()) + ".g.rscript";
		return graphPath;
	}

	void FromData(EntityData data)
	{
		Entity::FromData(data);

		scriptPath = data.GetPropertyString("script", scriptPath);
		const std::string graph = data.GetPropertyString("graph", "");
		if (!graph.empty()) scriptPath = CompiledScriptOf(graph);
		for (const auto& kv : data.Properties)
			if (kv.first.rfind("var_", 0) == 0) variables[kv.first.substr(4)] = kv.second;
	}


	std::unique_ptr<rscript::Instance> instance;

	void Start()
	{
		Entity::Start();
		if (scriptPath.empty()) return;

		// the level editor's assets folder is the game's GameData folder: the entity names the script relative to it
		std::string source = FileSystemEngine::ReadFile(scriptPath);
		if (source.empty())
		{
			const std::string inGameData = "GameData/" + scriptPath;
			source = FileSystemEngine::ReadFile(inGameData);
			if (!source.empty()) scriptPath = inGameData;   // the faults and trace files land beside the script
		}
		if (source.empty()) { std::fprintf(stderr, "logic_graph: cannot read '%s'\n", scriptPath.c_str()); return; }

		Run(source);
	}

	// Compiles and starts generated script text (what Start does with the file's content).
	bool Run(const std::string& source)
	{
		rs::ScriptHost& host = rs::ScriptHost::Shared();
		std::string errors;
		// Start() may have made scriptPath "GameData/..." already. The compile path must equal the one the Native AOT bake used
		// ("GameData/scripts/..."): a relative #include resolves from it.
		const std::string inGameData = scriptPath.rfind("GameData/", 0) == 0 ? scriptPath : "GameData/" + scriptPath;
		auto module = host.Compile(source, inGameData, &errors);
		if (!module) { std::fprintf(stderr, "logic_graph '%s': compile failed:\n%s\n", inGameData.c_str(), errors.c_str()); return false; }
		instance = host.Instantiate(module, this, scriptPath);
		if (!instance) { std::fprintf(stderr, "logic_graph '%s': could not create the instance\n", inGameData.c_str()); return false; }

		sourceLines.clear();
		{
			size_t from = 0;
			while (from <= source.size())
			{
				size_t to = source.find('\n', from);
				if (to == std::string::npos) to = source.size();
				sourceLines.push_back(source.substr(from, to - from));
				from = to + 1;
			}
		}
		instance->SetFaultHandler([this](const rscript::Fault& f) { ReportFault(f); });

		for (const auto& kv : variables) ApplyVariable(kv.first, kv.second);
		if (instance->Find("OnScriptInitialized").Valid()) instance->Call("OnScriptInitialized");
		const rscript::FunctionHandle start = instance->Find("OnStart");
		if (start.Valid())
		{
			const rscript::FunctionInfo* fi = instance->GetFunction(start);
			if (fi && fi->IsCoroutine()) { rscript::TaskId t = 0; instance->StartCoroutineValues(start, nullptr, 0, &t); }
			else instance->InvokeValues(start, nullptr, 0);
		}
		return true;
	}

	std::vector<std::string> sourceLines;
	std::string lastFaultNode;   // guid of the graph node whose generated statement faulted (for the editor's debug view)

	// Every generated statement ends with "// <node guid>", so a fault line names its node without a map file.
	static std::string NodeOfLine(const std::string& line)
	{
		const size_t k = line.rfind("// ");
		if (k == std::string::npos) return std::string();
		std::string g = line.substr(k + 3);
		while (!g.empty() && (g.back() == ' ' || g.back() == '\r')) g.pop_back();
		return g.find(' ') == std::string::npos ? g : std::string();
	}

	void ReportFault(const rscript::Fault& f)
	{
		lastFaultNode = f.line >= 1 && f.line <= sourceLines.size() ? NodeOfLine(sourceLines[f.line - 1]) : std::string();
		std::fprintf(stderr, "logic_graph '%s': script fault at line %u%s%s: %s\n", scriptPath.c_str(), f.line,
			lastFaultNode.empty() ? "" : ", node ", lastFaultNode.c_str(), f.message.c_str());
		// the editor's Graph panel reads this file ("Load faults"): every fault this entity has reported, newest last
		faultsJson += std::string(faultsJson.empty() ? "" : ",") + "{\"node\":\"" + JsonEscape(lastFaultNode) + "\",\"line\":" + std::to_string(f.line) +
			",\"message\":\"" + JsonEscape(f.message) + "\"}";
		FileSystemEngine::WriteFile(scriptPath + ".faults.json", "[" + faultsJson + "]");
	}

	std::string faultsJson;

	static std::string JsonEscape(const std::string& t)
	{
		std::string o;
		for (char c : t)
		{
			if (c == '"' || c == '\\') { o += '\\'; o += c; }
			else if (static_cast<unsigned char>(c) < 0x20) o += ' ';
			else o += c;
		}
		return o;
	}

	float traceTimer = 0.f;

	// <script>.trace.json: how often each graph node ran ({"<guid>": count}); the editor's "Load trace" shows it on the nodes.
	void FlushTrace(bool force)
	{
		rs::ScriptHost::TraceData& t = rs::ScriptHost::Trace(this);
		if (!t.dirty || (!force && traceTimer < 0.5f)) return;
		traceTimer = 0.f;
		t.dirty = false;
		std::string json;
		for (const auto& kv : t.counts)
			json += std::string(json.empty() ? "" : ",") + "\"" + JsonEscape(kv.first) + "\":" + std::to_string(kv.second);
		FileSystemEngine::WriteFile(scriptPath + ".trace.json", "{" + json + "}");
	}

	void Update()
	{
		if (!instance) return;
		instance->UpdateCoroutines(Time::DeltaTime);
		traceTimer += Time::DeltaTime;
		FlushTrace(false);
	}

	void Destroy()
	{
		if (instance) FlushTrace(true);
		Release();
		Entity::Destroy();
	}

	~LogicGraph() { Release(); }

private:

	void Release()
	{
		if (!instance) return;
		rs::ScriptHost::ReleaseSubscriptions(instance.get());
		instance.reset();
		rs::ScriptHost::ForgetTrace(this);
	}

	// the keyvalue text is converted to the type the global already has
	void ApplyVariable(const std::string& name, const std::string& text)
	{
		rscript::ScriptValue current;
		if (!instance->GetGlobalValue(name, current)) { std::fprintf(stderr, "logic_graph: no variable '%s'\n", name.c_str()); return; }
		rscript::ScriptValue v;
		switch (current.kind)
		{
		case rscript::ScriptValue::Kind::Bool: v = rscript::ScriptValue::Bool(text == "1" || text == "true"); break;
		case rscript::ScriptValue::Kind::Float: v = rscript::ScriptValue::Float(std::strtof(text.c_str(), nullptr)); break;
		case rscript::ScriptValue::Kind::Double: v = rscript::ScriptValue::Double(std::strtod(text.c_str(), nullptr)); break;
		case rscript::ScriptValue::Kind::String: v = rscript::ScriptValue::String(text); break;
		case rscript::ScriptValue::Kind::UInt: v = rscript::ScriptValue::UInt(std::strtoull(text.c_str(), nullptr, 10)); break;
		default: v = rscript::ScriptValue::Int(std::strtoll(text.c_str(), nullptr, 10)); break;
		}
		std::string err;
		if (!instance->SetGlobalValue(name, v, &err)) std::fprintf(stderr, "logic_graph: variable '%s': %s\n", name.c_str(), err.c_str());
	}

};
