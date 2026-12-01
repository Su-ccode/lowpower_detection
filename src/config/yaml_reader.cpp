#include "config/yaml_reader.h"

#include <yaml-cpp/yaml.h>

namespace lpd::yaml {

struct Node::Impl {
    explicit Impl(YAML::Node value) : node(std::move(value)) {}

    template <typename T>
    void read(T& value) const {
        if (node.IsNull()) throw Error("null value");
        try {
            value = node.as<T>();
        } catch (const YAML::Exception& error) {
            throw Error(error.what());
        }
    }

    YAML::Node node;
};

Node Node::loadSingle(std::istream& input) {
    try {
        const auto documents = YAML::LoadAll(input);
        if (documents.size() != 1) return {};
        return Node(std::make_shared<Impl>(documents.front()));
    } catch (const YAML::Exception& error) {
        throw Error(error.what());
    }
}

bool Node::isMap() const { return impl_ && impl_->node.IsMap(); }
bool Node::isSequence() const { return impl_ && impl_->node.IsSequence(); }
std::size_t Node::size() const { return impl_ ? impl_->node.size() : 0; }

Node Node::item(std::size_t index) const {
    if (!isSequence() || index >= size()) return {};
    return Node(std::make_shared<Impl>(impl_->node[index]));
}

std::vector<std::pair<Node, Node>> Node::entries() const {
    std::vector<std::pair<Node, Node>> result;
    if (!isMap()) return result;
    result.reserve(size());
    for (const auto& entry : impl_->node) {
        result.emplace_back(Node(std::make_shared<Impl>(entry.first)),
                            Node(std::make_shared<Impl>(entry.second)));
    }
    return result;
}

void Node::read(std::string& value) const { impl_->read(value); }
void Node::read(int& value) const { impl_->read(value); }
void Node::read(float& value) const { impl_->read(value); }
void Node::read(bool& value) const { impl_->read(value); }
void Node::read(std::vector<std::string>& value) const { impl_->read(value); }

Error Node::error(const std::string& message) const {
    const auto mark = impl_ ? impl_->node.Mark() : YAML::Mark::null_mark();
    return Error(YAML::RepresentationException(mark, message).what());
}

}  // namespace lpd::yaml
