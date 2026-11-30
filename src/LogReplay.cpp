#include "Pipeline.h"

#include "llvm/Support/MemoryBuffer.h"

using namespace llvm;

namespace irdiff {

bool traceLog(const std::string &Path, const DiffOptions &O,
              std::vector<PassStep> &Steps, std::vector<std::string> &Notes,
              std::string &Err) {
  auto Buf = MemoryBuffer::getFileOrSTDIN(Path);
  if (!Buf) {
    Err = Path + ": cannot read: " + Buf.getError().message();
    return false;
  }
  struct Seg {
    std::string Kind, Pass, Unit;
    const char *Begin = nullptr, *End = nullptr;
    bool Omitted = false;
    StringRef text() const { return StringRef(Begin, End - Begin); }
  };
  std::vector<Seg> Segs;
  StringRef Rest = (*Buf)->getBuffer();
  while (!Rest.empty()) {
    auto [Line, Next] = Rest.split('\n');
    const char *After = Rest.end() - Next.size();
    StringRef H = Line.trim();
    H.consume_front("; ");
    if (H.starts_with("*** IR Dump") || H.starts_with("*** IR Pass")) {
      Seg S;
      H = H.drop_front(4);
      H.consume_back(" ***");
      if (H.consume_front("IR Dump At Start")) {
        S.Kind = "Start";
      } else if (H.consume_front("IR Dump After ")) {
        S.Kind = "After";
      } else if (H.consume_front("IR Dump Before ")) {
        S.Kind = "Before";
      } else {
        S.Kind = "Other";
        S.Omitted = true;
      }
      if (H.consume_back(" omitted because no change") ||
          H.consume_back(" filtered out") || H.consume_back(" ignored"))
        S.Omitted = true;
      size_t On = H.find(" on ");
      S.Pass = H.substr(0, On).str();
      if (On != StringRef::npos)
        S.Unit = H.substr(On + 4).str();
      S.Begin = S.End = After;
      Segs.push_back(std::move(S));
    } else if (!Segs.empty()) {
      Segs.back().End = After;
    }
    Rest = Next;
  }
  if (Segs.empty()) {
    Err = Path + ": no '*** IR Dump' sections found; produce the log with "
                 "-print-after-all (or -print-changed) and -print-module-scope";
    return false;
  }
  // each snapshot is parsed once and reused as the next step's "before"
  std::unique_ptr<Loaded> Prev;
  unsigned Index = 0;
  for (Seg &S : Segs) {
    ++Index;
    StringRef Tx = S.text();
    if (S.Omitted || Tx.trim().empty())
      continue;
    if (!Tx.contains("target triple") && !Tx.contains("source_filename") &&
        !Tx.contains("; ModuleID")) {
      Err = Path + ": dump for '" + S.Pass +
            "' is not module-scoped; rerun "
            "with -print-module-scope";
      return false;
    }
    LoadResult R = loadModuleFromBuffer(Tx.str(), "dump", false);
    if (!R.L) {
      Err = Path + ": cannot parse dump after '" + S.Pass + "': " + R.Error;
      return false;
    }
    if (S.Kind == "Start" || S.Kind == "Before") {
      Prev = std::move(R.L);
      continue;
    }
    if (!Prev) {
      Notes.push_back("no initial snapshot before '" + S.Pass +
                      "'; its changes cannot be attributed");
      Prev = std::move(R.L);
      continue;
    }
    PassStep St;
    St.Run.Index = Index;
    St.Run.Pass = S.Pass;
    St.Run.Unit = S.Unit;
    St.Diff = diffModules(*Prev, *R.L, O);
    St.Diff.Compat.clear();
    bool Any = !St.Diff.ModuleChanges.empty();
    for (auto &F : St.Diff.Funcs)
      Any |= !F.Changes.empty();
    St.Run.Changed = Any;
    Prev = std::move(R.L);
    if (Any)
      Steps.push_back(std::move(St));
  }
  return true;
}

} // namespace irdiff
