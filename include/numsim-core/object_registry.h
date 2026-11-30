#ifndef NUMSIM_CORE_OBJECT_REGISTRY_H
#define NUMSIM_CORE_OBJECT_REGISTRY_H

#include "namespace.h"

#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <typeinfo>
#include <unordered_map>
#include <vector>

namespace numsim::core {

/// Abstract registry entry — a node that knows how to create an object
/// and optionally provide its parameter schema. Subclassed per concrete type.
///
/// @tparam Base            Polymorphic base type for created objects
/// @tparam ParameterSchema The parameter controller type, or void if no schema support
/// @tparam CtorArgs        Constructor argument types shared by all registered types
template<typename Base, typename ParameterSchema, typename... CtorArgs>
class registry_entry_base {
public:
  virtual ~registry_entry_base() = default;

  /// Create an instance of the registered type.
  virtual std::unique_ptr<Base> build(CtorArgs&... args) const = 0;

  /// Return the parameter schema for the registered type.
  virtual ParameterSchema build_parameters() const = 0;
};

/// Specialization when ParameterSchema is void — no schema support.
template<typename Base, typename... CtorArgs>
class registry_entry_base<Base, void, CtorArgs...> {
public:
  virtual ~registry_entry_base() = default;

  /// Create an instance of the registered type.
  virtual std::unique_ptr<Base> build(CtorArgs&... args) const = 0;
};

/// Typed registry entry — knows the concrete Derived type.
template<typename Derived, typename Base, typename ParameterSchema, typename... CtorArgs>
class registry_entry final : public registry_entry_base<Base, ParameterSchema, CtorArgs...> {
public:
  std::unique_ptr<Base> build(CtorArgs&... args) const override {
    return std::make_unique<Derived>(args...);
  }

  ParameterSchema build_parameters() const override {
    return Derived::parameters();
  }
};

/// Specialization when ParameterSchema is void — no build_parameters().
template<typename Derived, typename Base, typename... CtorArgs>
class registry_entry<Derived, Base, void, CtorArgs...> final
    : public registry_entry_base<Base, void, CtorArgs...> {
public:
  std::unique_ptr<Base> build(CtorArgs&... args) const override {
    return std::make_unique<Derived>(args...);
  }
};

/// Generic object registry.
///
/// Stores typed registry entries keyed by string name. Each entry knows
/// how to create objects and provide their parameter schemas.
///
/// instance() is the process-wide default registry. A host that needs its own
/// set of types constructs a registry; registries do not share entries.
///
/// @tparam Base            The polymorphic base type
/// @tparam ParameterSchema The parameter controller type returned by build_parameters()
/// @tparam CtorArgs        The constructor argument types all registered types share
///
/// Usage:
///   using my_factory = object_registry<MyBase, MyParamController, Config&>;
///   if (!my_factory::instance().register_type<MyDerived>("my_type"))
///     ...  // "my_type" already names another type
///   auto ptr = my_factory::instance().create("my_type", config);
///   auto schema = my_factory::instance().entry("my_type").build_parameters();
///
///   my_factory own;  // independent of instance()
///   if (!own.register_type<MyDerived>("my_type")) ...
template<typename Base, typename ParameterSchema, typename... CtorArgs>
class object_registry {
public:
  using entry_base = registry_entry_base<Base, ParameterSchema, CtorArgs...>;

  /// An empty registry, independent of instance().
  object_registry() = default;

  object_registry(const object_registry&) = delete;
  object_registry& operator=(const object_registry&) = delete;

  /// The process-wide default registry.
  static object_registry& instance() {
    static object_registry reg;
    return reg;
  }

  /// Register a concrete type under a string key.
  ///
  /// Returns true if the key names Derived after the call: it was new, or
  /// Derived was already registered under it. Returns false if the key names
  /// another type, which stays registered; see replace_type().
  template<typename Derived>
  [[nodiscard]] bool register_type(const std::string& key) {
    using entry_type = registry_entry<Derived, Base, ParameterSchema, CtorArgs...>;
    auto it = m_entries.find(key);
    if (it != m_entries.end()) {
      // typeid, not dynamic_cast: entry_type is final, and compilers may reduce
      // that cast to a vtable address, which can differ between shared libraries.
      const entry_base& existing = *it->second;
      return typeid(existing) == typeid(entry_type);
    }
    m_entries.emplace(key, std::make_shared<entry_type>());
    return true;
  }

  /// Make an existing key name Derived instead of its current type.
  ///
  /// Returns false, and registers nothing, if the key is unknown.
  template<typename Derived>
  [[nodiscard]] bool replace_type(const std::string& key) {
    using entry_type = registry_entry<Derived, Base, ParameterSchema, CtorArgs...>;
    auto it = m_entries.find(key);
    if (it == m_entries.end())
      return false;
    it->second = std::make_shared<entry_type>();
    return true;
  }

  /// Get the registry entry for a type (for direct access to build/build_parameters).
  /// The reference is valid until replace_type() is called for the key, clear() is
  /// called or the registry is destroyed. Objects built from it are not affected.
  const entry_base& entry(const std::string& key) const {
    auto it = m_entries.find(key);
    if (it == m_entries.end())
      throw std::runtime_error("object_registry::entry(): unknown type '" + key + "'");
    return *it->second;
  }

  /// Construct from string key + arguments.
  std::unique_ptr<Base> create(const std::string& key, CtorArgs&... args) const {
    return entry(key).build(args...);
  }

  /// Get the parameter schema for a registered type.
  /// Only available when ParameterSchema is not void.
  ParameterSchema schema(const std::string& key) const
    requires (!std::is_void_v<ParameterSchema>)
  {
    return entry(key).build_parameters();
  }

  /// Check if a type is registered.
  bool contains(const std::string& key) const {
    return m_entries.contains(key);
  }

  /// List all registered type names.
  std::vector<std::string> registered_types() const {
    std::vector<std::string> keys;
    keys.reserve(m_entries.size());
    for (auto& [k, _] : m_entries)
      keys.push_back(k);
    return keys;
  }

  /// Number of registered types.
  std::size_t size() const noexcept { return m_entries.size(); }

  /// Remove all registered types. Useful for test isolation.
  void clear() noexcept { m_entries.clear(); }

private:
  std::unordered_map<std::string, std::shared_ptr<entry_base>> m_entries;
};

} // namespace numsim::core

#endif // NUMSIM_CORE_OBJECT_REGISTRY_H
