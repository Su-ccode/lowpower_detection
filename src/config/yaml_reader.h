#ifndef LPD_YAML_READER_H
#define LPD_YAML_READER_H

#include <cstddef>
#include <iosfwd>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace lpd::yaml {

class Error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class Node {
public:
    Node() = default;
    static Node loadSingle(std::istream& input);

    explicit operator bool() const { return static_cast<bool>(impl_); }
    bool isMap() const;
    bool isSequence() const;
    std::size_t size() const;
    Node item(std::size_t index) const;
    std::vector<std::pair<Node, Node>> entries() const;

    void read(std::string& value) const;
    void read(int& value) const;
    void read(float& value) const;
    void read(bool& value) const;
    void read(std::vector<std::string>& value) const;

    Error error(const std::string& message) const;

private:
    struct Impl;
    explicit Node(std::shared_ptr<const Impl> impl) : impl_(std::move(impl)) {}

    std::shared_ptr<const Impl> impl_;
};

}  // namespace lpd::yaml

#endif  // LPD_YAML_READER_H
