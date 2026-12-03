#include "physics/ColliderInspector.h"

#include "graphics/ui/ImGuiSystem.h"
#include "history/EditorHistory.h"
#include "physics/ColliderUtils.h"
#include "scene/SceneHierarchy.h"
#include "scene/SceneObject.h"

#include <algorithm>
#include <cmath>
#include <imgui.h>
#include <limits>
#include <string>

namespace {
/// <summary>
/// 形状編集の開始・変更・終了を、単一のUndo操作として記録する
/// </summary>
/// <param name="history">編集履歴</param>
/// <param name="scene">物体と祖先の変形を参照するシーン</param>
/// <param name="id">編集対象ID</param>
/// <param name="object">変更を反映する物体</param>
/// <param name="edited">編集後の形状</param>
/// <param name="changed">入力欄の値が変わったか</param>
/// <returns>true:形状を変更した false:変更なし</returns>
bool ApplyEdit(EditorHistory &history, const Scene &scene, SceneObjectId id,
               SceneObject &object, const Collider &edited, bool changed) {
	if (ImGui::IsItemActivated() && !history.BeginCollider(id)) {
		return false;
	}

	bool applied = false;
	AxisAlignedBox bounds;

	if (changed && object.collider && *object.collider != edited &&
	    ColliderUtils::GetWorldBounds(edited, scene, id, bounds)) {
		if (!history.IsEditing() && !history.BeginCollider(id)) {
			return false;
		}

		object.collider = edited;
		applied = true;
	}

	if (ImGui::IsItemDeactivated() && !ImGui::IsAnyItemActive()) {
		history.CommitEdit();
	}

	return applied;
}

const char *ShapeLabel(Collider::Shape shape) {
	switch (shape) {
	case Collider::Shape::BOX:
		return "Box";
	case Collider::Shape::SPHERE:
		return "Sphere";
	default:
		return "Capsule";
	}
}

bool DrawShape(SceneObjectId id, const SceneObject &object, EditorHistory &history,
               bool hasWorld, const SceneWorldTransform &world) {
	bool changed = false;
	auto edited = *object.collider;
	if (ImGui::BeginCombo("Collider Shape", ShapeLabel(edited.shape))) {
		bool hasUnavailableShapes = false;
		for (const auto shape :
		     {Collider::Shape::BOX, Collider::Shape::SPHERE,
		      Collider::Shape::CAPSULE}) {
			Collider proposed = edited;
			proposed.shape = shape;
			AxisAlignedBox supportedBounds;
			if (!hasWorld || !ColliderUtils::GetWorldBounds(proposed, world.matrix, supportedBounds)) {
				hasUnavailableShapes = true;
				continue;
			}

			if (ImGui::Selectable(ShapeLabel(shape), edited.shape == shape)) {
				edited.shape = shape;
				changed |= history.SetCollider(id, edited);
			}

		}
		if (hasUnavailableShapes)
			ImGui::TextDisabled("Some shapes require a different transform.");

		ImGui::EndCombo();
	}
	return changed;
}

bool DrawDimensions(const ImGuiSystem &ui, const Scene &scene, SceneObjectId id,
                    SceneObject &object, EditorHistory &history) {
	bool changed = false;
	auto edited = *object.collider;
	bool valueChanged = ui.DragFloat3("Collider Center", edited.center,
	                                  0.01f, -10000, 10000);
	changed |= ApplyEdit(history, scene, id, object, edited, valueChanged);
	edited = *object.collider;

	if (edited.shape == Collider::Shape::BOX) {
		// 内部の半寸法は保持し、UIではローカル座標の全体の寸法を扱う。
		// doubleで表示し、既存データの大きな半寸法を2倍しても桁あふれさせない。
		double size[] = {double(edited.halfExtents.x) * 2,
		                 double(edited.halfExtents.y) * 2,
		                 double(edited.halfExtents.z) * 2};
		const double minimum = 0.002, maximum = 20000.0;
		valueChanged = ImGui::DragScalarN(
		    "Collider Size", ImGuiDataType_Double, size, 3, 0.01f, &minimum,
		    &maximum, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		const bool validSize =
		    std::all_of(std::begin(size), std::end(size), [](double value) {
			    return std::isfinite(value) && value > 0.0 &&
			           value <=
			               double((std::numeric_limits<float>::max)()) * 2;
		    });

		if (valueChanged && validSize) {
			edited.halfExtents = {static_cast<float>(size[0] * 0.5),
			                      static_cast<float>(size[1] * 0.5),
			                      static_cast<float>(size[2] * 0.5)};
		}

		changed |= ApplyEdit(history, scene, id, object, edited,
		                     valueChanged && validSize);

	} else {
		valueChanged =
		    ImGui::DragFloat("Collider Radius", &edited.radius, .01f, .001f,
		                     10000.f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
		changed |=
		    ApplyEdit(history, scene, id, object, edited, valueChanged);
		edited = *object.collider;

		if (edited.shape == Collider::Shape::CAPSULE) {
			double height = double(edited.halfHeight) * 2;
			const double minimum = .002, maximum = 20000;
			valueChanged = ImGui::DragScalar(
			    "Capsule Cylinder Height", ImGuiDataType_Double, &height,
			    .01f, &minimum, &maximum, "%.3f",
			    ImGuiSliderFlags_AlwaysClamp);
			if (std::isfinite(height) && height > 0 && height <= maximum)
				edited.halfHeight = static_cast<float>(height * .5);
			changed |=
			    ApplyEdit(history, scene, id, object, edited, valueChanged);
		}
	}
	return changed;
}

bool DrawCollisionLayer(SceneObjectId id, const SceneObject &object,
                        EditorHistory &history) {
	bool changed = false;
	auto edited = *object.collider;
	const auto layerLabel = edited.filter.layer == 0
	                            ? std::string{"0: Default"}
	                            : std::to_string(edited.filter.layer);
	if (ImGui::BeginCombo("Collision Layer", layerLabel.c_str())) {
		for (std::uint32_t layer = 0; layer < CollisionFilter::kLayerCount;
		     ++layer) {
			const auto label = layer == 0 ? std::string{"0: Default"}
			                              : std::to_string(layer);
			if (ImGui::Selectable(label.c_str(),
			                      edited.filter.layer == layer)) {
				edited.filter.layer = layer;
				changed |= history.SetCollider(id, edited);
			}
		}
		ImGui::EndCombo();
	}
	return changed;
}

bool DrawCollisionFilter(SceneObjectId id, const SceneObject &object,
                         EditorHistory &history) {
	bool changed = false;
	auto edited = *object.collider;

	if (ImGui::Checkbox("Is Trigger", &edited.isTrigger)) {
		changed |= history.SetCollider(id, edited);
	}

	changed |= DrawCollisionLayer(id, object, history);

	edited = *object.collider;
	const auto mask = edited.filter.mask;
	const char *maskLabel = mask == CollisionFilter::kAllLayers ? "Everything"
	                         : mask == 0 ? "Nothing" : "Custom";
	if (ImGui::BeginCombo("Collides With", maskLabel)) {
		if (mask != CollisionFilter::kAllLayers && ImGui::Selectable("Everything")) {
			edited.filter.mask = CollisionFilter::kAllLayers;
			changed |= history.SetCollider(id, edited);
		}

		if (mask != 0 && ImGui::Selectable("Nothing")) {
			edited.filter.mask = 0;
			changed |= history.SetCollider(id, edited);
		}

		ImGui::Separator();
		for (std::uint32_t layer = 0; layer < CollisionFilter::kLayerCount;
		     ++layer) {
			const auto bit = std::uint32_t{1} << layer;
			bool enabled = (edited.filter.mask & bit) != 0;
			const auto label = layer == 0 ? std::string{"0: Default"}
			                              : std::to_string(layer);
			if (ImGui::Checkbox(label.c_str(), &enabled)) {
				edited.filter.mask = enabled ? edited.filter.mask | bit
				                             : edited.filter.mask & ~bit;
				changed |= history.SetCollider(id, edited);
			}
		}
		ImGui::EndCombo();
	}
	return changed;
}
} // namespace

bool ColliderInspector::Draw(const ImGuiSystem &ui, const Scene &scene,
                             SceneObjectId id, SceneObject &object,
                             EditorHistory &history, bool &fitRequested) const {
	fitRequested = false;

	if (!object.collider) {
		return false;
	}

	const auto scope = std::to_string(id);
	ImGui::PushID(scope.c_str());
	ImGui::PushID("ColliderInspector");
	bool changed = false;

	const bool open = ui.CollapsingHeader("Collider");
	ImGui::SetItemTooltip("Right-click for collider actions.");
	if (ImGui::BeginPopupContextItem("ColliderActions")) {
		fitRequested = object.HasMesh() && ui.MenuItem("Fit Collider to Model");
		if (ui.MenuItem("Remove Collider", nullptr, true))
			changed |= history.SetCollider(id, std::nullopt);
		ImGui::EndPopup();
	}
	if (open && object.collider) {
		SceneWorldTransform world;
		const bool hasWorld = SceneHierarchy::GetWorldTransform(scene, id, world);
		AxisAlignedBox bounds;
		if (!hasWorld || !ColliderUtils::GetWorldBounds(*object.collider, world.matrix, bounds)) {
			ImGui::TextWrapped(
			    "The collider cannot be represented at this transform. Adjust "
			    "its shape or the object's transform.");
		}

		changed |= DrawShape(id, object, history, hasWorld, world);

		changed |= DrawDimensions(ui, scene, id, object, history);

		changed |= DrawCollisionFilter(id, object, history);
	}

	ImGui::PopID();
	ImGui::PopID();
	return changed;
}
