#include "codegen.hpp"

using std::unordered_map;
using std::string;
using std::unique_ptr;

using std::make_unique;
using std::move;

namespace lang {

    void Codegen::generate(const ast::Program& program) {}
    void Codegen::print_ir() const {}
    bool Codegen::write_ir_to_file(const std::string& filename) const {}

}