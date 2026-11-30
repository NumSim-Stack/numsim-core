#include <numsim-core/object_registry.h>

#include <gtest/gtest.h>

#include <memory>
#include <stdexcept>
#include <type_traits>

namespace {
struct shape {
  virtual ~shape() = default;
  virtual int value() const = 0;
};

struct schema {
  int id;
};

struct type_a : shape {
  explicit type_a(int v) : m_value(v) {}
  int value() const override { return m_value; }
  static schema parameters() { return {1}; }
  int m_value;
};

struct type_b : shape {
  explicit type_b(int v) : m_value(-v) {}
  int value() const override { return m_value; }
  static schema parameters() { return {2}; }
  int m_value;
};

using registry = numsim::core::object_registry<shape, schema, int>;
using registry_no_schema = numsim::core::object_registry<shape, void, int>;

static_assert(std::is_default_constructible_v<registry>);
static_assert(std::is_default_constructible_v<registry_no_schema>);
static_assert(!std::is_copy_constructible_v<registry>);
static_assert(!std::is_copy_assignable_v<registry>);
static_assert(!std::is_move_constructible_v<registry>);
static_assert(!std::is_move_assignable_v<registry>);

// instance() is process-wide: every test starts with it empty.
struct object_registry_test : ::testing::Test {
  void SetUp() override { registry::instance().clear(); }
  void TearDown() override { registry::instance().clear(); }
};
} // namespace

TEST_F(object_registry_test, constructed_registry_is_empty) {
  ASSERT_TRUE(registry::instance().register_type<type_a>("a"));
  registry const reg{};
  EXPECT_EQ(reg.size(), 0u);
  EXPECT_FALSE(reg.contains("a"));
}

TEST_F(object_registry_test, type_is_unknown_to_other_registries) {
  registry first;
  registry second;
  ASSERT_TRUE(first.register_type<type_a>("a"));

  EXPECT_TRUE(first.contains("a"));
  EXPECT_FALSE(second.contains("a"));
  EXPECT_FALSE(registry::instance().contains("a"));

  int arg = 3;
  EXPECT_EQ(first.create("a", arg)->value(), 3);
  EXPECT_THROW(second.create("a", arg), std::runtime_error);
  EXPECT_THROW(second.schema("a"), std::runtime_error);
  EXPECT_THROW(registry::instance().create("a", arg), std::runtime_error);
}

TEST_F(object_registry_test, type_in_instance_is_unknown_to_constructed) {
  registry reg;
  ASSERT_TRUE(registry::instance().register_type<type_a>("a"));

  EXPECT_TRUE(registry::instance().contains("a"));
  EXPECT_FALSE(reg.contains("a"));
}

TEST_F(object_registry_test, same_key_can_name_different_types) {
  registry first;
  registry second;
  ASSERT_TRUE(first.register_type<type_a>("x"));
  ASSERT_TRUE(second.register_type<type_b>("x"));

  int arg = 3;
  EXPECT_EQ(first.create("x", arg)->value(), 3);
  EXPECT_EQ(second.create("x", arg)->value(), -3);
  EXPECT_EQ(first.schema("x").id, 1);
  EXPECT_EQ(second.schema("x").id, 2);
}

TEST_F(object_registry_test, clear_leaves_other_registries) {
  registry first;
  registry second;
  ASSERT_TRUE(first.register_type<type_a>("a"));
  ASSERT_TRUE(second.register_type<type_a>("a"));
  ASSERT_TRUE(registry::instance().register_type<type_a>("a"));

  first.clear();

  EXPECT_FALSE(first.contains("a"));
  EXPECT_TRUE(second.contains("a"));
  EXPECT_TRUE(registry::instance().contains("a"));
}

TEST_F(object_registry_test, created_object_outlives_its_registry) {
  std::unique_ptr<shape> obj;
  {
    registry reg;
    ASSERT_TRUE(reg.register_type<type_a>("a"));
    int arg = 3;
    obj = reg.create("a", arg);
  }
  EXPECT_EQ(obj->value(), 3);
}

TEST_F(object_registry_test, registries_without_schema_are_independent) {
  registry_no_schema first;
  registry_no_schema second;
  ASSERT_TRUE(first.register_type<type_a>("a"));

  int arg = 3;
  EXPECT_EQ(first.create("a", arg)->value(), 3);
  EXPECT_THROW(second.create("a", arg), std::runtime_error);
}

TEST_F(object_registry_test, registering_the_same_type_again_is_accepted) {
  registry reg;
  EXPECT_TRUE(reg.register_type<type_a>("a"));
  auto const& entry = reg.entry("a");
  EXPECT_TRUE(reg.register_type<type_a>("a"));

  EXPECT_EQ(&reg.entry("a"), &entry);
  EXPECT_EQ(reg.size(), 1u);
  int arg = 3;
  EXPECT_EQ(reg.create("a", arg)->value(), 3);
}

TEST_F(object_registry_test, another_type_under_a_key_is_rejected) {
  registry reg;
  ASSERT_TRUE(reg.register_type<type_a>("a"));
  EXPECT_FALSE(reg.register_type<type_b>("a"));

  EXPECT_EQ(reg.size(), 1u);
  int arg = 3;
  EXPECT_EQ(reg.create("a", arg)->value(), 3);
  EXPECT_EQ(reg.schema("a").id, 1);
}

TEST_F(object_registry_test, one_type_under_two_keys_is_accepted) {
  registry reg;
  EXPECT_TRUE(reg.register_type<type_a>("a"));
  EXPECT_TRUE(reg.register_type<type_a>("alias"));
  EXPECT_EQ(reg.size(), 2u);
}

TEST_F(object_registry_test, rejected_type_can_be_registered_after_clear) {
  registry reg;
  ASSERT_TRUE(reg.register_type<type_a>("a"));
  ASSERT_FALSE(reg.register_type<type_b>("a"));
  reg.clear();
  EXPECT_TRUE(reg.register_type<type_b>("a"));
}

TEST_F(object_registry_test, replace_type_replaces) {
  registry reg;
  ASSERT_TRUE(reg.register_type<type_a>("a"));
  EXPECT_TRUE(reg.replace_type<type_b>("a"));

  int arg = 3;
  EXPECT_EQ(reg.create("a", arg)->value(), -3);
  EXPECT_EQ(reg.schema("a").id, 2);
  EXPECT_TRUE(reg.register_type<type_b>("a"));
  EXPECT_FALSE(reg.register_type<type_a>("a"));
}

TEST_F(object_registry_test, replace_type_of_an_unknown_key_registers_nothing) {
  registry reg;
  EXPECT_FALSE(reg.replace_type<type_a>("a"));
  EXPECT_FALSE(reg.contains("a"));
  EXPECT_EQ(reg.size(), 0u);
}

TEST_F(object_registry_test, conflict_without_schema) {
  registry_no_schema reg;
  EXPECT_TRUE(reg.register_type<type_a>("a"));
  EXPECT_TRUE(reg.register_type<type_a>("a"));
  EXPECT_FALSE(reg.register_type<type_b>("a"));
  EXPECT_TRUE(reg.replace_type<type_b>("a"));

  int arg = 3;
  EXPECT_EQ(reg.create("a", arg)->value(), -3);
}
