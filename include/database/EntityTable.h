#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <QJsonArray>
#include <QJsonDocument>
#include <QString>

#include "Database.h"

namespace Configs {
    // A cell of the other kind, which only an edit from outside leaves behind, reads as 0 or empty.
    inline int64_t EntityNumber(const Database::Value& value) {
        const auto* number = std::get_if<int64_t>(&value);
        return number != nullptr ? *number : 0;
    }

    inline QString EntityText(const Database::Value& value) {
        const auto* text = std::get_if<std::string>(&value);
        return text != nullptr ? QString::fromStdString(*text) : QString();
    }

    inline QJsonDocument EntityJson(const Database::Value& value) { return QJsonDocument::fromJson(EntityText(value).toUtf8()); }

    inline QList<int> EntityIds(const Database::Value& value) { return QJsonArray2QListInt(EntityJson(value).array()); }

    // From an object or an array.
    template<typename Json>
    std::string EntityJsonText(const Json& json) { return QJsonDocument(json).toJson(QJsonDocument::Compact).toStdString(); }

    inline std::string EntityIdsText(const QList<int>& ids) { return EntityJsonText(QListInt2QJsonArray(ids)); }

    // One column of an entity's table.
    template<typename Entity>
    struct EntityColumn {
        std::string name;
        std::string ddl;
        std::function<Database::Value(const Entity&)> value;
        // Empty for a column that is written only.
        std::function<void(Entity&, const Database::Value&)> read = {};
        // Instead of value: the column belongs to the row alone, and a new row gets this expression.
        std::string initial = {};

        // Whole numbers, bools and enums.
        template<auto Member>
        static EntityColumn number(const std::string& name, const std::string& ddl) {
            return {name, ddl, [](const Entity& entity) { return static_cast<int64_t>(entity.*Member); },
                    [](Entity& entity, const Database::Value& value) {
                        entity.*Member = static_cast<std::remove_reference_t<decltype(entity.*Member)>>(EntityNumber(value));
                    }};
        }

        template<auto Member>
        static EntityColumn text(const std::string& name, const std::string& ddl) {
            return {name, ddl, [](const Entity& entity) { return (entity.*Member).toStdString(); },
                    [](Entity& entity, const Database::Value& value) { entity.*Member = EntityText(value); }};
        }

        // A list of ids as a JSON array.
        template<auto Member>
        static EntityColumn ids(const std::string& name, const std::string& ddl) {
            return {name, ddl, [](const Entity& entity) { return EntityIdsText(entity.*Member); },
                    [](Entity& entity, const Database::Value& value) { entity.*Member = EntityIds(value); }};
        }
    };

    // The SQL of a table that holds one entity per row, built from its columns. An entity is read in their order. The id and the
    // two time stamps are added here.
    template<typename Entity>
    class EntityTable {
    public:
        // Without a WHERE.
        std::string select;
        // For Database::writeRows. insert fails for an id that is there, update changes nothing for one that is not.
        std::string insert;
        std::string update;
        std::string upsert;

        EntityTable(std::string table, std::vector<EntityColumn<Entity>> tableColumns, std::string tableConstraints = {})
            : name(std::move(table)), columns(std::move(tableColumns)), constraints(std::move(tableConstraints)) {
            std::string selected = "id", names = "id", values = "?", assigned, replaced;
            int parameter = 1;
            for (const auto& column : columns) {
                names += ", " + column.name;
                if (!column.value) {
                    values += ", " + column.initial;
                    continue;
                }
                values += ", ?";
                selected += ", " + column.name;
                assigned += column.name + " = ?" + std::to_string(++parameter) + ", ";
                replaced += column.name + " = excluded." + column.name + ", ";
            }
            const std::string stamp = "updated_at = strftime('%s', 'now')";
            select = "SELECT " + selected + " FROM " + name;
            insert = "INSERT INTO " + name + " (" + names + ") VALUES (" + values + ")";
            update = "UPDATE " + name + " SET " + assigned + stamp + " WHERE id = ?1";
            upsert = insert + " ON CONFLICT(id) DO UPDATE SET " + replaced + stamp;
        }

        // Database::createTable
        std::set<std::string> create(Database& db) const {
            std::vector<std::pair<std::string, std::string>> all{{"id", "INTEGER PRIMARY KEY"}};
            for (const auto& column : columns) all.emplace_back(column.name, column.ddl);
            for (const char* stamp : {"created_at", "updated_at"}) all.emplace_back(stamp, "INTEGER NOT NULL DEFAULT (strftime('%s', 'now'))");
            return db.createTable(name, all, constraints);
        }

        // For the three writes; a new entity's id comes first and is still to be filled in.
        Database::Row rowOf(const Entity& entity) const {
            Database::Row row{static_cast<int64_t>(entity.id)};
            for (const auto& column : columns) {
                if (column.value) row.push_back(column.value(entity));
            }
            return row;
        }

        // From a row of select.
        std::shared_ptr<Entity> entityOf(const Database::Row& row) const {
            auto entity = std::make_shared<Entity>();
            entity->id = static_cast<int>(EntityNumber(row.front()));
            size_t index = 0;
            for (const auto& column : columns) {
                if (!column.value) continue;
                ++index;
                if (column.read) column.read(*entity, row[index]);
            }
            return entity;
        }

    private:
        std::string name;
        std::vector<EntityColumn<Entity>> columns;
        std::string constraints;
    };
}
