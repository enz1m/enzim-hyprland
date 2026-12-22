#include "DataDevice.hpp"

wl_data_device_manager_dnd_action selectDndAction(uint32_t allowed, uint32_t requested, uint32_t preferred) {
    constexpr uint32_t COPY = WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY;
    constexpr uint32_t MOVE = WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE;
    for (const uint32_t action : {requested, preferred, COPY, MOVE}) {
        if (action & allowed)
            return sc<wl_data_device_manager_dnd_action>(action);
    }
    return WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE;
}

bool IDataSource::hasDnd() {
    return false;
}

bool IDataSource::dndDone() {
    return false;
}

bool IDataSource::used() {
    return m_wasUsed;
}

void IDataSource::markUsed() {
    m_wasUsed = true;
}

eDataSourceType IDataSource::type() {
    return DATA_SOURCE_TYPE_WAYLAND;
}

void IDataSource::sendDndFinished() {
    ;
}

uint32_t IDataSource::actions() {
    return 7; // all
}

uint32_t IDataSource::preferredDndAction() {
    return WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE;
}

void IDataSource::sendDndDropPerformed() {
    ;
}

void IDataSource::sendDndAction(wl_data_device_manager_dnd_action a) {
    ;
}

void IDataOffer::markDead() {
    ;
}
